/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs's repair
 *   Desktop Core Program
 **********************************************************/
#include "desktopformat.h"

#include <algorithm>
#include <base/clock.h>
#include <base/log.h>
#include <string.h>
#include <unordered_set>

// Repairing a volume nothing has mounted. See services/storage.md#repairing.
//
// It goes over the volume as a scrub does, from the newest checkpoint whose structures, table and
// directories read whole, and keeps a bit for every block that reaches. Nothing else uses the
// volume meanwhile, so a block marked used that nothing reaches cannot be one a commit is about to
// name, as it could on a mounted volume, and is freed. Then every object no directory names is put
// back, and one commit writes all of it.
namespace desktop::filesystem {
namespace {

// The directory at the volume's root that objects whose recorded parent is gone are put back in.
constexpr char kLostFiles[] = "Lost files";

// What an object put back is named: its number, which no other has.
std::string numbered(Inode number) { return "#" + std::to_string(number); }
} // namespace

base::Async<bool> DesktopFormat::repair(Reader &reader, bool holes, ScrubReport &into) {
  // The superblock and every checkpoint that checks, newest first; whether the newest opened is
  // decided again below, one at a time.
  (void)co_await probe(reader);
  if (candidates_.empty() || !committing_) {
    co_return false;
  }
  if (superblock_.sealed()) {
    desktop::base::logError("%s is sealed, and is written again rather than repaired.",
                            superblock_.label.c_str());
    co_return false;
  }

  auto newest = candidates_.front().checkpoint.generation;
  std::vector<uint8_t> reached;
  std::vector<Loss> losses;
  auto chosen = candidates_.size();

  // The newest that opens, which is used whatever the walk finds if no older one reads whole, gone
  // over again once `settling`.
  auto opens = candidates_.size();
  auto settling = false;
  for (size_t at = 0; at < candidates_.size(); ++at) {
    const auto &candidate = candidates_[at];
    if (candidate.checkpoint.key) {
      desktop::base::logError("%s is encrypted; unlock it, and it can be scrubbed.",
                              superblock_.label.c_str());
      co_return false;
    }

    checkpoint_ = candidate.checkpoint;
    storedCheckpoint_ = candidate.stored;
    storedCheckpointAt_ = candidate.at;
    if (!co_await openCheckpoint(reader)) {
      desktop::base::logWarning("%s's checkpoint of generation %llu does not open.",
                                superblock_.label.c_str(),
                                static_cast<unsigned long long>(candidate.checkpoint.generation));
      continue;
    }

    // Every block this checkpoint and its snapshots reach, each copy checked and a damaged one
    // written again, as a scrub does.
    reached.assign(static_cast<size_t>((superblock_.blockCount + 7) / 8), 0);
    losses.clear();
    reached_ = &reached;
    scrubWrites_ = true;
    ScrubReport report;
    ScrubPlace place;
    auto ok = true;
    for (auto more = true; ok && more;) {
      auto held = co_await committing_->lock();
      more = co_await scrubPiece(reader, place, report, losses, ok);
    }
    reached_ = nullptr;
    if (!ok) {
      continue;
    }

    // The structures or the table lost go back to an older checkpoint, if one opens and reads
    // whole: nothing since has reused its blocks, or they would not match. Failing that, the
    // newest that opens, gone over again. A directory lost is written again below.
    auto lost =
        std::any_of(losses.begin(), losses.end(), [](const Loss &loss) { return loss.metadata; });
    opens = std::min(opens, at);
    if (lost && !settling && (at + 1 < candidates_.size())) {
      desktop::base::logWarning("%s's checkpoint of generation %llu lost its own structures; "
                                "trying the one before.",
                                superblock_.label.c_str(),
                                static_cast<unsigned long long>(candidate.checkpoint.generation));
      continue;
    }
    if (lost && !settling && (opens != at)) {
      settling = true;
      at = opens - 1;
      continue;
    }

    into = std::move(report);
    into.generation = candidate.checkpoint.generation;
    into.fellBack = at != 0;
    chosen = at;
    break;
  }
  if (chosen == candidates_.size()) {
    desktop::base::logError("No checkpoint of %s opens.", superblock_.label.c_str());
    co_return false;
  }

  // The next commit supersedes every checkpoint on the volume, the newer ones a fallback passed
  // over among them.
  checkpoint_.generation = newest;

  // What files share, counted again from what each names, before a hole lets go of a block one
  // names. See services/storage.md#clones.
  if ((!shared_.empty() || checkpoint_.shared.size) &&
      !co_await countShared(reader, checkpoint_.table)) {
    desktop::base::logError("%s's files could not be read to count what they share.",
                            superblock_.label.c_str());
    co_return false;
  }

  // Files with damaged data made holes, if asked: a file's loss is resolved once every block it
  // lost is a hole.
  std::vector<bool> resolved(losses.size(), false);
  if (holes) {
    for (size_t at = 0; at < losses.size(); ++at) {
      const auto &loss = losses[at];
      if (!loss.object || (loss.type != desktopfs::kTypeFile)) {
        continue;
      }
      auto *object = co_await objectAt(reader, loss.object);
      if (!object) {
        continue;
      }
      Busy busy(*this, *object);
      auto held = co_await load(reader, *object);
      for (const auto &[first, end] : loss.ranges) {
        object = held ? co_await objectAt(reader, loss.object) : nullptr;
        held = object && co_await ensure(reader, *object, first, end);
      }
      object = co_await objectAt(reader, loss.object);
      if (!held || !object) {
        continue;
      }
      for (const auto &[first, end] : loss.ranges) {
        std::vector<uint64_t> lost;
        object->blocks.each(first, end, [&](uint64_t index, const desktopfs::Pointer &pointer) {
          give(pointer);
          lost.push_back(index);
        });
        for (auto index : lost) {
          object->blocks.set(index, {});
          markChanged(*object, index);
          ++into.holes;
        }
      }
      object->rewritten = true;
      changed(*object);
      resolved[at] = true;
    }
  }

  std::unordered_set<Inode> rebuilt;
  if (!co_await rebuildMaps(reader, reached, into) || !co_await reattach(reader, into, rebuilt)) {
    co_return false;
  }

  // What is left damaged, reported: a directory written again is not.
  std::vector<Loss> left;
  for (size_t at = 0; at < losses.size(); ++at) {
    resolved[at] = resolved[at] || (losses[at].object && rebuilt.contains(losses[at].object));
    if (!resolved[at]) {
      left.push_back(losses[at]);
      continue;
    }
    for (const auto &[first, end] : losses[at].ranges) {
      into.damaged -= std::min<uint64_t>(into.damaged, end - first);
    }
  }
  (void)co_await reportLosses(reader, left, into);

  // A whole pass, recorded as a scrub's is.
  scrubbed(into);
  dirty_ = true;
  if (!co_await commit(reader)) {
    desktop::base::logError("%s's repair could not be written.", superblock_.label.c_str());
    co_return false;
  }

  desktop::base::logInfo(
      "Repaired %s from its checkpoint of generation %llu%s: %llu block(s) "
      "freed, %llu marked used, %llu object number(s) corrected, %llu "
      "object(s) put back, %llu block(s) made holes.",
      superblock_.label.c_str(), static_cast<unsigned long long>(into.generation),
      into.fellBack ? ", an older one than the newest" : "",
      static_cast<unsigned long long>(into.freed), static_cast<unsigned long long>(into.claimed),
      static_cast<unsigned long long>(into.numbers),
      static_cast<unsigned long long>(into.reattached),
      static_cast<unsigned long long>(into.holes));
  co_return true;
}

base::Async<bool> DesktopFormat::rebuildMaps(Reader &reader, std::vector<uint8_t> &reached,
                                             ScrubReport &into) {
  auto count = superblock_.blockCount;
  auto reach = [&](uint64_t block) {
    if (block && (block < count)) {
      reached[static_cast<size_t>(block / 8)] |= static_cast<uint8_t>(1u << (block % 8));
    }
  };
  auto reachPointer = [&](const desktopfs::Pointer &pointer) { eachBlock(pointer, reach); };

  // Besides what the walk reached: both root areas, the intent log, what replaying it gave the
  // objects it names, and every block the dead and kept lists hold for the snapshots.
  for (uint64_t at = 0; at < desktopfs::kRootAreaBlocks; ++at) {
    for (auto end : {false, true}) {
      reach(desktopfs::rootBlock(count, at, end));
    }
  }
  reached[0] |= 1;
  for (auto block : logBlocks_) {
    reach(block);
  }
  for (const auto &[number, object] : active_) {
    object->blocks.each(
        [&](uint64_t, const desktopfs::Pointer &pointer) { reachPointer(pointer); });
    for (const auto &[index, pointer] : object->placed) {
      reachPointer(pointer);
    }
  }
  for (const auto &entry : keptEntries_) {
    reach(entry.block);
  }

  std::vector<desktopfs::Snapshot> kept;
  if (!co_await readSnapshots(reader, kept)) {
    co_return false;
  }
  std::vector<desktopfs::ObjectHeader> lists{dead_.header};
  for (const auto &snapshot : kept) {
    lists.push_back(snapshot.dead);
  }
  for (const auto &header : lists) {
    Structure list;
    std::vector<desktopfs::Freed> entries;
    if (co_await readDead(reader, header, list, entries)) {
      for (const auto &entry : entries) {
        reach(entry.block);
      }
    }
  }

  // The free map: what is reached and marked free is marked, and what is marked and not reached
  // freed. A freed block goes back at once, since no checkpoint names it.
  for (uint64_t block = 0; block < count; ++block) {
    auto wanted = (reached[static_cast<size_t>(block / 8)] & (1u << (block % 8))) != 0;
    if (used(block) && !wanted) {
      untakeBlock(block, false);
      ++into.freed;
    } else if (!used(block) && wanted) {
      mark(block);
      --free_;
      ++into.claimed;
    }
  }

  // The object map: a number in use exactly when the table fills its slot, and the free numbers to
  // match. A slot it has filled and the map has free is published again, which sets the bit; one
  // the map has in use that the table has cleared is published cleared.
  for (auto number = desktopfs::kFirstObject; number < nextObject_; ++number) {
    desktopfs::ObjectHeader header;
    auto filled = co_await headerAt(reader, number, header);
    auto byte = static_cast<size_t>(number / 8);
    auto marked = (byte < objectBits_.size()) && (objectBits_[byte] & (1u << (number % 8)));
    if (filled == marked) {
      continue;
    }
    ++into.numbers;

    auto free = std::find(freeObjects_.begin(), freeObjects_.end(), number);
    if (filled) {
      if (free != freeObjects_.end()) {
        freeObjects_.erase(free);
      }
      if (auto *object = co_await objectAt(reader, number)) {
        changed(*object);
      }
    } else {
      auto cleared = std::make_unique<Object>();
      cleared->loaded = true;
      install(number, std::move(cleared));
      changed(*objects_.at(number));
      giveObject(number);
    }
  }
  co_return true;
}

base::Async<bool> DesktopFormat::reattach(Reader &reader, ScrubReport &into,
                                          std::unordered_set<Inode> &rebuilt) {
  // Every object the table holds, and the names each directory's records give, as far as they
  // read. A directory whose records do not is rebuilt from the objects that record it as parent.
  std::vector<Inode> numbers;
  std::vector<Inode> broken;
  std::unordered_set<Inode> named{desktopfs::kObjectRoot};
  for (auto number = desktopfs::kObjectRoot; number < nextObject_; ++number) {
    auto *object = co_await objectAt(reader, number);
    if (!object) {
      continue;
    }
    numbers.push_back(number);
    if (object->header.type != desktopfs::kTypeDirectory) {
      continue;
    }

    auto naming = co_await naming_->lock();
    std::vector<desktopfs::Record> records;
    if (!co_await this->records(reader, number, records)) {
      broken.push_back(number);
      continue;
    }
    for (const auto &record : records) {
      named.insert(record.object);
    }
  }

  auto parentOf = [&](Inode number) -> base::Async<Inode> {
    auto *object = co_await objectAt(reader, number);
    co_return object ? object->header.parent : desktopfs::kObjectNone;
  };
  auto isDirectory = [&](Inode number) -> base::Async<bool> {
    auto *object = co_await objectAt(reader, number);
    co_return object && (object->header.type == desktopfs::kTypeDirectory);
  };

  for (auto directory : broken) {
    std::vector<desktopfs::Record> records;
    for (auto number : numbers) {
      auto *object = co_await objectAt(reader, number);
      if (object && (number != desktopfs::kObjectRoot) && (object->header.parent == directory)) {
        records.push_back({number, 0, object->header.type, 0, numbered(number)});
      }
    }

    // A directory of one block names it as its root, which is freed with the records it held.
    auto *object = co_await objectAt(reader, directory);
    if (!object) {
      continue;
    }
    if (!object->loaded && !object->header.levels && object->header.root.block) {
      object->blocks.clear();
      object->blocks.set(0, object->header.root);
      object->loaded = true;
    }
    // Packed afresh, since what it holds cannot be read to change.
    auto naming = co_await naming_->lock();
    std::vector<std::vector<uint8_t>> packed;
    if (!packRecords(records, packed) ||
        !co_await setContents(reader, *object, packed, packed.size() * desktopfs::kBlockSize,
                              false)) {
      desktop::base::logError("%s's directory %llu could not be written again.",
                              superblock_.label.c_str(),
                              static_cast<unsigned long long>(directory));
      continue;
    }
    for (const auto &record : records) {
      named.insert(record.object);
      ++into.reattached;
    }
    rebuilt.insert(directory);
    desktop::base::logWarning("%s's directory %llu could not be read, and was written again with "
                              "the %zu object(s) that record it as parent, named by their numbers.",
                              superblock_.label.c_str(), static_cast<unsigned long long>(directory),
                              records.size());
  }

  // Every other object no directory names: in its recorded parent, or in Lost files.
  Inode lostFiles = desktopfs::kObjectNone;
  for (auto number : numbers) {
    if (named.contains(number)) {
      continue;
    }
    auto parent = co_await parentOf(number);
    if ((parent == number) || !co_await isDirectory(parent)) {
      if (!lostFiles) {
        desktopfs::Record found;
        {
          auto naming = co_await naming_->lock();
          if (co_await findRecord(reader, desktopfs::kObjectRoot, kLostFiles, found)) {
            lostFiles = found.object;
          }
        }
        Entry made;
        uint64_t now = 0;
        (void)base::clockGet(Clock::kRealtime, &now);
        if (!lostFiles &&
            (co_await create(reader, desktopfs::kObjectRoot, kLostFiles, true, 0755,
                             now / desktopfs::kNanoseconds, made) == SystemCallError::kSuccess)) {
          lostFiles = made.inode;
        }
        if (!lostFiles) {
          co_return false;
        }
      }
      parent = lostFiles;
    }

    auto *object = co_await objectAt(reader, number);
    if (!object) {
      continue;
    }
    desktopfs::Record record{number, 0, object->header.type, 0, numbered(number)};
    {
      auto naming = co_await naming_->lock();
      if (!co_await changeRecords(reader, parent, nullptr, &record, false)) {
        continue;
      }
    }
    object = co_await objectAt(reader, number);
    if (object) {
      object->header.parent = parent;
      changed(*object);
    }
    ++into.reattached;
    desktop::base::logWarning("%s's object %llu was named by no directory, and is now %s in "
                              "directory %llu.",
                              superblock_.label.c_str(), static_cast<unsigned long long>(number),
                              record.name.c_str(), static_cast<unsigned long long>(parent));
  }
  co_return true;
}
} // namespace desktop::filesystem
