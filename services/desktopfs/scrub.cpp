/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs's scrub
 *   Desktop Core Program
 **********************************************************/
#include "desktopformat.h"

#include <base/clock.h>
#include <base/log.h>
#include <base/registry.h>
#include <power.rpc.h>
#include <string.h>

// Going over every block of a mounted volume, checking each against the pointer naming it and
// writing a damaged copy of a mirrored block again from a good one. See
// services/storage.md#scrubbing.
//
// A pass goes over the roots oldest first: each snapshot, then the live volume. A block is in every
// checkpoint from its birth until the volume stops using it, so one born no later than the snapshot
// before a root was in that snapshot too, and was gone over with it: each root's pass skips every
// node and block born no later than that, and a node skipped takes everything under it with it,
// since no node is born earlier than what it names. Every block is read once a pass.
//
// Each piece holds committing_. A block a checkpoint or snapshot names is freed for reuse only by a
// commit, so while a piece holds it nothing can take a block the piece reads and write something
// else there, and writing the good copy of a block over the damaged one cannot overwrite anything
// else. Between pieces anything may change, so each piece finds its way again from the checkpoint
// as it is then.
namespace desktop::filesystem {
namespace {

// What a piece reads, give or take the rest of a node: four of the background buffers a pass reads
// through, at most a few milliseconds of a solid-state device, which is what a commit or an fsync
// may wait for it.
constexpr uint64_t kScrubPiece = 1024;

// How long after a whole pass the next is due, and how long after the volume is mounted a
// background pass may start at the soonest, which keeps it out of the way of starting up.
constexpr uint64_t kScrubEvery = uint64_t{30} * 24 * 60 * 60 * 1000000000;
constexpr uint64_t kScrubSettle = uint64_t{10} * 60 * 1000000000;

// How often a background pass asks again whether the machine is on mains power.
constexpr uint64_t kPowerEvery = uint64_t{60} * 1000000000;

// What of a root a pass is going over: the live volume's own structures, which no snapshot holds,
// then the object table, then each object in it.
constexpr uint32_t kStageStructures = 0;
constexpr uint32_t kStageTable = 1;
constexpr uint32_t kStageObjects = 2;

uint64_t monotonic() {
  return static_cast<uint64_t>(base::MonotonicClock::now().time_since_epoch().count());
}

uint64_t wallClock() {
  uint64_t nanoseconds = 0;
  (void)base::clockGet(Clock::kRealtime, &nanoseconds);
  return nanoseconds;
}

// How a range of a tree's data blocks reads in a report: bytes of a file, blocks of anything else.
std::string lostText(uint16_t type, const std::vector<std::pair<uint64_t, uint64_t>> &lost) {
  std::string text;
  for (const auto &[first, end] : lost) {
    char range[96];
    if (type == desktopfs::kTypeFile) {
      snprintf(range, sizeof(range), "bytes %llu to %llu",
               static_cast<unsigned long long>(first * desktopfs::kBlockSize),
               static_cast<unsigned long long>(end * desktopfs::kBlockSize));
    } else {
      snprintf(range, sizeof(range), "blocks %llu to %llu", static_cast<unsigned long long>(first),
               static_cast<unsigned long long>(end));
    }
    text += (text.empty() ? "" : ", ") + std::string(range);
  }
  return text;
}
} // namespace

base::Async<bool> DesktopFormat::scrub(Reader &reader, bool asked, bool writable,
                                       ScrubReport &into) {
  // A snapshot mounted as a volume is gone over with the live volume, whose scrub reaches it.
  if (locked_ || snapshotOf_ || !committing_ || !scrubTurn_) {
    co_return false;
  }

  if (asked) {
    ++scrubAsked_;
    auto turn = co_await scrubTurn_->lock();
    --scrubAsked_;
    scrubWrites_ = writable;

    ScrubPlace place;
    auto ok = true;
    while (co_await scrubOnce(reader, place, into, ok)) {
    }
    if (!ok) {
      co_return false;
    }

    into.whole = true;
    scrubbed(into);
    background_ = {};
    backgroundReport_ = {};
    co_return !dirty_ || co_await commit(reader);
  }

  // In the background, a pass is due once a month, not soon after the volume is mounted, and only
  // on mains power; one asked for meanwhile takes over, and this one stops.
  if (!writable || !scrubDue()) {
    co_return true;
  }
  auto turn = co_await scrubTurn_->lock();
  if (!scrubDue() || !co_await onMains(reader)) {
    co_return true;
  }
  scrubWrites_ = true;
  if (!background_.root && !background_.stage) {
    desktop::base::logInfo("Scrubbing %s, which is due.", superblock_.label.c_str());
  }

  auto powerAsked = monotonic();
  for (auto more = true; more;) {
    if (scrubAsked_) {
      co_return true;
    }
    if (!co_await reader.quiet()) {
      co_return false;
    }
    if (scrubAsked_) {
      co_return true;
    }
    if (monotonic() - powerAsked > kPowerEvery) {
      if (!co_await onMains(reader)) {
        co_return true;
      }
      powerAsked = monotonic();
    }

    auto ok = true;
    more = co_await scrubOnce(reader, background_, backgroundReport_, ok);
    if (!ok) {
      co_return false;
    }
  }

  backgroundReport_.whole = true;
  scrubbed(backgroundReport_);
  into = std::move(backgroundReport_);
  background_ = {};
  backgroundReport_ = {};
  co_return true;
}

base::Async<bool> DesktopFormat::scrubOnce(Reader &reader, ScrubPlace &place, ScrubReport &into,
                                           bool &ok) {
  // Each piece's losses are described once committing_ is let go, since finding a path takes
  // naming_, which is never taken holding it.
  std::vector<Loss> losses;
  auto more = false;
  {
    auto held = co_await committing_->lock();
    more = co_await scrubPiece(reader, place, into, losses, ok);
  }
  co_await reportLosses(reader, losses, into);
  co_return more;
}

bool DesktopFormat::scrubDue() const {
  if (superblock_.sealed() || halted_ || locked_) {
    return false;
  }
  if (monotonic() - mountedAt_ < kScrubSettle) {
    return false;
  }
  auto last = scrubbedAt_ ? scrubbedAt_ : checkpoint_.time;
  return wallClock() >= last + kScrubEvery;
}

base::Async<bool> DesktopFormat::onMains(Reader &reader) {
  // A machine with no power service, or none that answers, is taken to have no battery.
  auto opened = co_await base::openService(reader.executor(), "power.status");
  if (!opened.ok()) {
    co_return true;
  }

  base::rpc::Client transport(reader.executor(), opened.handles.service.take(),
                              rpc::PowerStatus::kInterfaceId);
  rpc::PowerStatus::Client power(transport);
  transport.start();
  auto status = co_await power.statusRequest().send();
  transport.close();

  // On its battery is with an adapter present that reports itself offline, as services/power.md
  // has it for the screen's timeouts.
  co_return !status.ok() || !status.results().getAcPresent() || status.results().getAcOnline();
}

void DesktopFormat::scrubbed(const ScrubReport &report) {
  if (report.damaged) {
    desktop::base::logWarning("Scrubbed %s: %llu block(s) read, %llu copies written again, and "
                              "%llu damaged that nothing could repair.",
                              superblock_.label.c_str(),
                              static_cast<unsigned long long>(report.checked),
                              static_cast<unsigned long long>(report.repaired),
                              static_cast<unsigned long long>(report.damaged));
  } else {
    desktop::base::logInfo("Scrubbed %s: %llu block(s) read and %llu copies written again.",
                           superblock_.label.c_str(),
                           static_cast<unsigned long long>(report.checked),
                           static_cast<unsigned long long>(report.repaired));
  }

  // Recorded by the next commit, which a sealed volume never makes, nor one mounted read-only.
  if (superblock_.sealed() || halted_ || !scrubWrites_) {
    return;
  }
  scrubbedAt_ = wallClock();
  damaged_ = report.damaged != 0;
  dirty_ = true;
}

base::Async<bool> DesktopFormat::scrubPiece(Reader &reader, ScrubPlace &place, ScrubReport &into,
                                            std::vector<Loss> &losses, bool &ok) {
  ok = true;
  std::vector<desktopfs::Snapshot> kept;
  if (!co_await readSnapshots(reader, kept)) {
    ok = false;
    co_return false;
  }

  // The root at or after where the pass got to: one forgotten meanwhile passes it to the next.
  size_t at = 0;
  while ((at < kept.size()) && (kept[at].generation < place.root)) {
    ++at;
  }
  auto live = at == kept.size();
  auto root = live ? kScrubLive : kept[at].generation;
  if (root != place.root) {
    place = {root, live ? kStageStructures : kStageTable, 0, 0};
  }
  auto bound = at ? kept[at - 1].generation : uint64_t{0};
  const auto table = live ? checkpoint_.table : kept[at].table;
  auto where = live ? std::string() : ("snapshot \"" + kept[at].name + "\"");

  // The table block the objects of the last were read from.
  constexpr uint64_t kPerTableBlock = desktopfs::kBlockSize / desktopfs::kObjectHeaderSize;
  auto tableBlock = ~uint64_t{0};
  std::vector<uint8_t> headers(desktopfs::kBlockSize);

  std::vector<std::pair<uint64_t, uint64_t>> lost;
  auto stop = into.checked + kScrubPiece;
  while (into.checked < stop) {
    lost.clear();

    if (place.stage == kStageStructures) {
      // The live volume's own structures, and every snapshot's dead list, none of which is in an
      // object table.
      std::vector<std::pair<std::string, desktopfs::ObjectHeader>> structures = {
          {"the free map", checkpoint_.map},
          {"the object map", checkpoint_.objects},
          {"the snapshot table", checkpoint_.snapshots},
          {"the dead list", checkpoint_.dead},
          {"the kept list", checkpoint_.kept},
          {"the shared-block table", checkpoint_.shared},
      };
      for (const auto &snapshot : kept) {
        structures.emplace_back("the dead list of snapshot \"" + snapshot.name + "\"",
                                snapshot.dead);
      }
      if (place.item >= structures.size()) {
        place = {place.root, kStageTable, 0, 0};
        continue;
      }

      const auto &[name, header] = structures[static_cast<size_t>(place.item)];
      auto next = co_await scrubTree(reader, header, 0, true, place.index, into, lost);
      if (!lost.empty()) {
        losses.push_back({0, desktopfs::kTypeNone, name + ": " + lostText(0, lost), lost, true});
      }
      place.index = (next >= header.blocks()) ? 0 : next;
      place.item += place.index ? 0 : 1;
      continue;
    }

    if (place.stage == kStageTable) {
      auto next = co_await scrubTree(reader, table, bound, true, place.index, into, lost);
      if (!lost.empty()) {
        losses.push_back({0, desktopfs::kTypeNone,
                          (where.empty() ? "" : where + ", ") + "the object table: " +
                              lostText(0, lost) + ", whose objects are lost with them",
                          lost, live});
      }
      place.index = (next >= table.blocks()) ? 0 : next;
      if (!place.index) {
        place = {place.root, kStageObjects, desktopfs::kObjectRoot, 0};
      }
      continue;
    }

    // Each object the table holds. Past the last, the root is done, and with the live volume, the
    // pass.
    if (place.item >= table.size / desktopfs::kObjectHeaderSize) {
      if (live) {
        place = {};
        co_return false;
      }
      place = {place.root + 1, 0, 0, 0};
      co_return true;
    }

    auto index = place.item / kPerTableBlock;
    if (index != tableBlock) {
      // A table block that cannot be read, which going over the table reported, loses its objects.
      desktopfs::Pointer pointer;
      if (!co_await dataPointer(reader, table, index, pointer) || !pointer.block ||
          !co_await readBlock(reader, pointer, headers.data())) {
        place = {place.root, kStageObjects, (index + 1) * kPerTableBlock, 0};
        continue;
      }
      tableBlock = index;
    }

    // An object whose root is born no later than the snapshot before was in it, whole.
    desktopfs::ObjectHeader header;
    auto number = place.item;
    if (!desktopfs::readObjectHeader(
            headers.data() + (number % kPerTableBlock) * desktopfs::kObjectHeaderSize, header) ||
        !header.root.block || (header.root.birth <= bound)) {
      place = {place.root, kStageObjects, number + 1, 0};
      continue;
    }

    auto next = co_await scrubTree(reader, header, bound, header.type != desktopfs::kTypeFile,
                                   place.index, into, lost);
    if (!lost.empty()) {
      losses.push_back({live ? number : 0, header.type,
                        live ? lostText(header.type, lost)
                             : (where + ", object " + std::to_string(number) + ": " +
                                lostText(header.type, lost)),
                        lost, false});
    }
    place.index = (next >= header.blocks()) ? 0 : next;
    place.item += place.index ? 0 : 1;
  }

  co_return true;
}

base::Async<uint64_t> DesktopFormat::scrubTree(Reader &reader,
                                               const desktopfs::ObjectHeader &header,
                                               uint64_t bound, bool lowest, uint64_t from,
                                               ScrubReport &into,
                                               std::vector<std::pair<uint64_t, uint64_t>> &lost) {
  auto count = header.blocks();
  if (from >= count) {
    co_return count;
  }

  std::vector<bool> good;
  if (!header.levels) {
    if (header.root.block && (header.root.birth > bound)) {
      if (!co_await scrubBlocks(reader, {header.root}, lowest, good, nullptr, into)) {
        co_return count;
      }
      if (!good.front()) {
        lost.emplace_back(0, 1);
      }
    }
    co_return count;
  }

  // Down the nodes over `from`, each checked if `from` is the first block it covers, since an
  // earlier piece checked it otherwise and it is only read again to find the way.
  auto pointer = header.root;
  std::vector<uint8_t> node(desktopfs::kBlockSize);
  for (auto level = header.levels;; --level) {
    auto span = uint64_t{1} << (desktopfs::kFanoutShift * level);
    auto first = from & ~(span - 1);
    auto end = std::min(first + span, count);
    if (!pointer.block || (pointer.birth <= bound)) {
      co_return end;
    }

    auto readable = false;
    if (from == first) {
      if (!co_await scrubBlocks(reader, {pointer}, (level > 1) || lowest, good, node.data(),
                                into)) {
        co_return end;
      }
      readable = good.front();
      if (!readable) {
        lost.emplace_back(first, end);
      }
    } else {
      readable = co_await readBlock(reader, pointer, node.data());
    }
    if (!readable) {
      co_return end;
    }

    if (level > 1) {
      pointer = desktopfs::readPointer(node.data(), desktopfs::slotFor(from, level));
      continue;
    }

    // The node above the data: its blocks from `from` to its end.
    std::vector<desktopfs::Pointer> data;
    std::vector<uint64_t> indices;
    for (auto index = from; index < end; ++index) {
      auto child = desktopfs::readPointer(node.data(), static_cast<uint32_t>(index - first));
      if (child.block && (child.birth > bound)) {
        data.push_back(child);
        indices.push_back(index);
      }
    }
    if (co_await scrubBlocks(reader, data, lowest, good, nullptr, into)) {
      for (size_t at = 0; at < data.size(); ++at) {
        if (good[at]) {
          continue;
        }
        if (!lost.empty() && (lost.back().second == indices[at])) {
          ++lost.back().second;
        } else {
          lost.emplace_back(indices[at], indices[at] + 1);
        }
      }
    }
    co_return end;
  }
}

base::Async<bool> DesktopFormat::scrubBlocks(Reader &reader,
                                             const std::vector<desktopfs::Pointer> &pointers,
                                             bool metadata, std::vector<bool> &good,
                                             uint8_t *contents, ScrubReport &into) {
  good.assign(pointers.size(), false);
  if (pointers.empty()) {
    co_return true;
  }

  // A background buffer, whose transfers go through the reader's second connection and past its
  // cache, so they read the device itself and hold up nothing a program waits for.
  auto held = co_await reader.claimBackground();
  if (!held) {
    co_return false;
  }
  constexpr size_t kBlock = desktopfs::kBlockSize;
  auto slots = held.size() / kBlock;
  auto writable = scrubWrites_ && !readOnly() && !halted_ && !reader.readOnly();
  auto mirrored = [this](const desktopfs::Pointer &pointer) {
    return superblock_.mirror && (pointer.flags & desktopfs::kPointerMirrored) &&
           (partner(pointer.block) < superblock_.blockCount);
  };

  std::vector<uint8_t> one(kBlock);
  std::vector<uint8_t> two(kBlock);
  constexpr size_t kNone = SIZE_MAX;
  for (size_t first = 0; first < pointers.size();) {
    // As many blocks as the buffer holds with their copies, each in a slot of its own.
    std::vector<Reader::Segment> segments;
    std::vector<std::pair<size_t, size_t>> slotsOf;
    auto end = first;
    for (; end < pointers.size(); ++end) {
      const auto &pointer = pointers[end];
      auto copy = mirrored(pointer);
      if (segments.size() + (copy ? 2 : 1) > slots) {
        break;
      }
      auto at = segments.size();
      auto inside = pointer.block && (pointer.block < superblock_.blockCount);
      if (inside) {
        segments.push_back({deviceBlock(pointer.block), perBlock_, at * kBlock, 0});
      }
      if (inside && copy) {
        segments.push_back({deviceBlock(partner(pointer.block)), perBlock_, (at + 1) * kBlock, 0});
      }
      slotsOf.emplace_back(inside ? at : kNone, (inside && copy) ? at + 1 : kNone);
    }

    // Together, and failing that each alone, so one bad sector costs its block alone.
    std::vector<bool> read(segments.size(), co_await reader.readSegments(segments, held));
    if (!segments.empty() && !read.front()) {
      for (size_t at = 0; at < segments.size(); ++at) {
        read[at] = co_await reader.readSegments({segments[at]}, held);
      }
    }

    for (auto at = first; at < end; ++at) {
      const auto &pointer = pointers[at];
      auto [slot, copySlot] = slotsOf[at - first];

      // A repair keeps every block a tree names, matching or not.
      if (reached_) {
        eachBlock(pointer, [this](uint64_t block) {
          if (block < superblock_.blockCount) {
            (*reached_)[static_cast<size_t>(block / 8)] |= static_cast<uint8_t>(1u << (block % 8));
          }
        });
      }

      auto matches = [&](size_t which, uint8_t *plain) {
        if ((which == kNone) || !read[which]) {
          return false;
        }
        memcpy(plain, held.data() + which * kBlock, kBlock);
        return decipher(pointer.key, pointer.block, plain) && (checkOf(plain) == pointer.check);
      };

      ++into.checked;
      auto ok = matches(slot, one.data());
      auto copied = false;
      if (copySlot != kNone) {
        ++into.checked;
        copied = matches(copySlot, two.data());

        // The copy that matches, as stored, over the one that does not.
        if ((ok != copied) && writable) {
          auto damaged = ok ? partner(pointer.block) : pointer.block;
          auto buffer = co_await reader.buffer();
          if (buffer) {
            memcpy(buffer.data(), held.data() + (ok ? slot : copySlot) * kBlock, kBlock);
            if (co_await reader.write(deviceBlock(damaged), perBlock_, buffer)) {
              ++into.repaired;
              desktop::base::logWarning(
                  "Block %llu of %s did not match the pointer naming it, and "
                  "was written again from its copy at block %llu.",
                  static_cast<unsigned long long>(damaged), superblock_.label.c_str(),
                  static_cast<unsigned long long>(ok ? pointer.block : partner(pointer.block)));
            }
          }
        }
      } else if (metadata && superblock_.mirror) {
        ++into.single;
      }

      good[at] = ok || copied;
      if (!good[at]) {
        ++into.damaged;
      } else if (contents) {
        memcpy(contents + (at * kBlock), ok ? one.data() : two.data(), kBlock);
      }
    }
    first = end;
  }

  co_return true;
}

base::Async<bool> DesktopFormat::dataPointer(Reader &reader, const desktopfs::ObjectHeader &header,
                                             uint64_t index, desktopfs::Pointer &into) {
  into = header.root;
  std::vector<uint8_t> node(desktopfs::kBlockSize);
  for (auto level = header.levels; level && into.block; --level) {
    if (!co_await readBlock(reader, into, node.data())) {
      co_return false;
    }
    into = desktopfs::readPointer(node.data(), desktopfs::slotFor(index, level));
  }
  co_return true;
}

base::Async<bool> DesktopFormat::reportLosses(Reader &reader, std::vector<Loss> &losses,
                                              ScrubReport &into) {
  for (auto &loss : losses) {
    // An object of the live volume is named by its path, found through each one's parent.
    if (loss.object) {
      auto naming = co_await naming_->lock();
      std::string path;
      auto number = loss.object;
      for (unsigned depth = 0; (depth < 64) && (number != desktopfs::kObjectRoot); ++depth) {
        auto *object = co_await objectAt(reader, number);
        std::vector<desktopfs::Record> held;
        if (!object || !co_await records(reader, object->header.parent, held)) {
          path.clear();
          break;
        }
        std::string name;
        for (const auto &record : held) {
          name = (record.object == number) ? record.name : name;
        }
        if (name.empty()) {
          path.clear();
          break;
        }
        path = "/" + name + path;
        number = object->header.parent;
      }
      auto named = (loss.object == desktopfs::kObjectRoot) ? std::string("/")
                   : path.empty() ? ("object " + std::to_string(loss.object))
                                  : path;
      loss.text = named +
                  ((loss.type == desktopfs::kTypeDirectory) ? " (a directory): "
                   : (loss.type == desktopfs::kTypeSymlink) ? " (a link): "
                                                            : ": ") +
                  loss.text;
    }

    desktop::base::logError("%s is damaged and could not be repaired: %s.",
                            superblock_.label.c_str(), loss.text.c_str());
    into.damage.push_back(std::move(loss.text));
  }
  losses.clear();
  co_return true;
}
} // namespace desktop::filesystem
