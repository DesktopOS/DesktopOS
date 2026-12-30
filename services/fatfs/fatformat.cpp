/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   FAT32 as a file system format
 *   Desktop Core Program
 **********************************************************/
#include "fatformat.h"

#include <algorithm>
#include <base/log.h>
#include <filesystem/name.h>
#include <stdio.h>
#include <string.h>

namespace desktop::filesystem {
namespace {

// A chain longer than this means the FAT loops, the one way a corrupt table could exhaust this
// process's resources rather than produce one wrong answer.
constexpr size_t kMaximumChain = 1u << 22;

// How many "~n" short names are tried before a name is refused. A directory with a hundred names
// differing only after the sixth character is not something this system writes; giving up beats a
// search that grows with the directory.
constexpr unsigned kMaximumTail = 99;

// What FAT allows, since it stores no permission bits: anything may be read and run, and written
// unless it is a file with the read-only attribute. A directory's attribute is ignored, as Windows
// ignores it, which uses it to mark folders it customizes. See services/files.md#permissions.
uint16_t modeOf(bool directory, bool readOnly) { return (!directory && readOnly) ? 0555 : 0755; }
} // namespace

base::Async<bool> FatFormat::probe(Reader &reader) {
  auto boot = co_await reader.read(0, 1);
  if (!boot) {
    co_return false;
  }

  const char *error = nullptr;
  if (!fat::readGeometry(boot.data(), reader.blockSize(), geometry_, error)) {
    co_return false;
  }

  // The device's block size and the boot block's claim should agree; a volume where they disagree
  // is not read.
  if (geometry_.bytesPerBlock != reader.blockSize()) {
    desktop::base::logWarning("The device block size is %u bytes but the boot block says %u.",
                              reader.blockSize(), geometry_.bytesPerBlock);
    co_return false;
  }

  if (geometry_.bytesPerCluster() > reader.bufferSize()) {
    desktop::base::logWarning(
        "A volume has clusters of %u bytes, which is more than one read moves.",
        geometry_.bytesPerCluster());
    co_return false;
  }

  // The weaker of the two labels. The root directory record is what a rename updates, so it takes
  // precedence; it is found when the root is listed, which mounting does next.
  label_ = geometry_.bootLabel;

  char identifier[sizeof("fat:00000000")];
  snprintf(identifier, sizeof(identifier), "fat:%08x", geometry_.volumeSerial);
  identifier_ = identifier;

  desktop::base::logDebug("A volume is FAT32: %u clusters of %u bytes, root at %u.",
                          geometry_.clusterCount, geometry_.bytesPerCluster(),
                          geometry_.rootCluster);
  co_return true;
}

base::Async<FatFormat::Chain> FatFormat::chainOf(Reader &reader, Inode file) {
  for (const auto &known : chains_) {
    if (known.first == file) {
      co_return known.second;
    }
  }

  std::vector<uint32_t> chain;
  auto first = static_cast<uint32_t>(file);

  // A zero-length file has no first cluster, which is an empty chain, not a broken one.
  if (first) {
    std::vector<uint8_t> table(geometry_.bytesPerBlock);
    uint64_t cached = 0;
    auto anyCached = false;

    for (auto cluster = first; geometry_.holds(cluster);) {
      chain.push_back(cluster);
      if (chain.size() > kMaximumChain) {
        desktop::base::logError("A cluster chain does not end.");
        co_return nullptr;
      }

      uint64_t block = 0;
      uint32_t offset = 0;
      fat::fatEntry(geometry_, cluster, block, offset);

      // One FAT block holds a run of consecutive entries, and an in-order chain walks that run, so
      // usually the table is read once per several hundred clusters.
      if (!anyCached || (block != cached)) {
        auto read = co_await reader.read(block, 1);
        if (!read) {
          co_return nullptr;
        }

        memcpy(table.data(), read.data(), table.size());
        cached = block;
        anyCached = true;
      }

      auto next = fat::readEntry(table.data(), offset);
      if ((next >= fat::kEndOfChain) || (next == fat::kBadCluster) || (next == cluster)) {
        break;
      }

      cluster = next;
    }
  }

  // Another request may have walked the same chain while this one read, and a modification may
  // have changed it since. The cached copy is the one kept up to date, so it wins.
  for (const auto &known : chains_) {
    if (known.first == file) {
      co_return known.second;
    }
  }

  auto shared = std::make_shared<std::vector<uint32_t>>(std::move(chain));
  chains_.emplace_back(file, shared);
  co_return shared;
}

void FatFormat::forgetChain(Inode file) {
  for (size_t index = 0; index < chains_.size(); ++index) {
    if (chains_[index].first == file) {
      chains_.erase(chains_.begin() + static_cast<long>(index));
      return;
    }
  }
}

std::vector<uint32_t> *FatFormat::changeChain(Inode file) {
  for (auto &known : chains_) {
    if (known.first == file) {
      if (known.second.use_count() > 1) {
        known.second = std::make_shared<std::vector<uint32_t>>(*known.second);
      }
      return known.second.get();
    }
  }
  return nullptr;
}

base::AsyncMutex &FatFormat::changing(Reader &reader) {
  if (!changing_) {
    changing_.emplace(reader.executor());
  }
  return *changing_;
}

base::Async<bool> FatFormat::scan(Reader &reader, Inode directory, fat::Scanner &scanner,
                                  std::vector<fat::Entry> &into) {
  auto chain = co_await chainOf(reader, directory);
  if (!chain || chain->empty()) {
    desktop::base::logWarning("A directory occupies no clusters.");
    co_return false;
  }

  // A cluster larger than the buffer is read in pieces, and one scanner spanning them lets a long
  // name split across the boundary decode.
  auto perCluster = geometry_.bytesPerCluster();
  auto perBlock = geometry_.bytesPerBlock;
  for (auto cluster : *chain) {
    for (uint32_t done = 0; done < perCluster;) {
      auto want = std::min(perCluster - done, static_cast<uint32_t>(reader.bufferSize()));
      auto read =
          co_await reader.read(geometry_.blockOf(cluster) + done / perBlock, want / perBlock);
      if (!read) {
        co_return false;
      }
      if (!scanner.scan(read.data(), want, into)) {
        co_return true;
      }
      done += want;
    }
  }
  co_return true;
}

base::Async<SystemCallError> FatFormat::list(Reader &reader, Inode directory,
                                             std::vector<Entry> &into) {
  fat::Scanner scanner;
  std::vector<fat::Entry> records;
  if (!co_await scan(reader, directory, scanner, records)) {
    co_return SystemCallError::kUnexpected;
  }

  // The label from a root directory record, which a rename updates and so takes precedence over the
  // boot block's copy. Only the root may hold one. Taken from the first listing alone, which
  // mounting makes: a later one may have been read before setLabel() changed the record.
  if ((directory == root()) && !labelRead_) {
    labelRead_ = true;
    if (!scanner.label().empty()) {
      label_ = scanner.label();
    }
  }

  into.reserve(records.size());
  for (auto &record : records) {
    // Designated initializers, since a positional initializer silently assigns to the wrong field
    // when Entry gains one, a mistake archive.cpp notes having made.
    into.push_back(Entry{
        .name = std::move(record.name),
        .inode = record.cluster,
        .size = record.size,
        .kind = record.directory ? Kind::kDirectory : Kind::kFile,
        .allocated = record.directory ? 0 : clustersOf(record.size),
        .mode = modeOf(record.directory, record.readOnly),
        .modified = record.modified,
    });
  }

  co_return SystemCallError::kSuccess;
}

base::Async<Extent> FatFormat::extent(Reader &reader, Inode file, uint64_t offset) {
  // FAT writes a cluster where it reads it.
  auto chain = co_await chainOf(reader, clusterOf(file));
  if (!chain) {
    co_return Extent{};
  }

  auto perCluster = geometry_.bytesPerCluster();
  auto index = static_cast<size_t>(offset / perCluster);
  if (index >= chain->size()) {
    co_return Extent{};
  }

  // An in-order chain is a run of consecutive clusters, and reporting runs rather than single
  // clusters means one read per run instead of per cluster.
  auto skip = static_cast<uint32_t>(offset % perCluster);
  uint64_t run = perCluster - skip;
  for (auto next = index + 1; next < chain->size(); ++next) {
    if ((*chain)[next] != (*chain)[next - 1] + 1) {
      break;
    }

    run += perCluster;
  }

  co_return Extent{geometry_.blockOf((*chain)[index]) + skip / geometry_.bytesPerBlock, run};
}

// Everything below modifies the volume.

base::Async<FatFormat::Located> FatFormat::locate(Reader &reader, Inode directory,
                                                  const std::string &name) {
  Located found;
  fat::Scanner scanner;
  std::vector<fat::Entry> records;
  if (!co_await scan(reader, directory, scanner, records)) {
    co_return found;
  }

  for (auto &record : records) {
    if (record.name == name) {
      found.entry = std::move(record);
      found.found = true;
      break;
    }
  }

  co_return found;
}

uint32_t FatFormat::clusterOf(Inode file) const {
  if (!(file & kOrphanInode)) {
    return static_cast<uint32_t>(file);
  }

  auto at = orphans_.find(file);
  return (at != orphans_.end()) ? at->second.cluster : 0;
}

base::Async<FatFormat::Target> FatFormat::target(Reader &reader, const Place &place) {
  Target found;
  if (place.orphan()) {
    auto at = orphans_.find(place.inode);
    if (at != orphans_.end()) {
      found.entry.cluster = at->second.cluster;
      found.entry.size = at->second.size;
      found.entry.modified = at->second.modified;
      found.orphan = &at->second;
      found.found = true;
    }
    co_return found;
  }

  auto located = co_await locate(reader, place.directory, place.name);
  found.entry = std::move(located.entry);
  found.found = located.found;
  co_return found;
}

base::Async<bool> FatFormat::writeRecord(Reader &reader, const Place &place, const Target &found,
                                         uint32_t first, uint64_t size, uint64_t modified) {
  if (found.orphan) {
    found.orphan->cluster = first;
    found.orphan->size = size;
    found.orphan->modified = modified;
    co_return true;
  }

  auto updated = [&](uint8_t *record, uint32_t) {
    fat::updateRecord(record, first, size, modified);
  };

  auto records = co_await chainOf(reader, place.directory);
  co_return records &&co_await editRecords(reader, records,
                                           found.entry.first + found.entry.records - 1, 1, updated);
}

Entry FatFormat::entryOf(const Place &place, const Target &found, uint32_t first, uint64_t size,
                         uint64_t modified) const {
  return Entry{.name = place.name,
               .inode = found.orphan ? place.inode : first,
               .size = size,
               .kind = Kind::kFile,
               .allocated = clustersOf(size),
               .mode = modeOf(false, found.entry.readOnly),
               .modified = modified};
}

base::Async<bool> FatFormat::editRecords(Reader &reader, Chain chain, uint32_t first,
                                         uint32_t count,
                                         const std::function<void(uint8_t *, uint32_t)> &edit) {
  auto perBlock = geometry_.bytesPerBlock / fat::kRecordSize;
  auto perCluster = geometry_.recordsPerCluster();

  // A block at a time, since a run of records can cross a block boundary and reading records
  // individually would cost a transfer per record.
  for (uint32_t done = 0; done < count;) {
    auto at = first + done;
    auto cluster = at / perCluster;
    if (!chain || (cluster >= chain->size())) {
      co_return false;
    }

    auto within = at % perCluster;
    auto block = geometry_.blockOf((*chain)[cluster]) + within / perBlock;
    auto offset = within % perBlock;

    auto here = perBlock - offset;
    if (here > count - done) {
      here = count - done;
    }

    auto held = co_await reader.read(block, 1);
    if (!held) {
      co_return false;
    }

    // An edit that changes nothing, as rewriting a record with the time it already holds does, is
    // not written: FAT keeps times to two seconds, so most of a file's writes leave its record as
    // it was.
    auto *records = held.data() + offset * fat::kRecordSize;
    std::vector<uint8_t> before(records, records + here * fat::kRecordSize);
    for (uint32_t index = 0; index < here; ++index) {
      edit(records + index * fat::kRecordSize, done + index);
    }

    if (memcmp(before.data(), records, before.size()) && !co_await reader.write(block, 1, held)) {
      co_return false;
    }

    done += here;
  }

  co_return true;
}

base::Async<bool> FatFormat::countFree(Reader &reader) {
  if (countedFree_) {
    co_return true;
  }

  // Counts from the table itself, not from the FSInfo hint, which fat.h documents as a cache: the
  // table is authoritative, and a stale hint left by another system would otherwise be reported.
  // A buffer at a time, since the whole table is read and these reads are not worth caching.
  auto limit = fat::kFirstCluster + geometry_.clusterCount;
  auto perBlock = geometry_.entriesPerBlock();
  auto perRead = static_cast<uint32_t>(reader.bufferSize() / geometry_.bytesPerBlock);
  uint64_t free = 0;

  uint64_t block = 0;
  uint64_t lastBlock = 0;
  uint32_t offset = 0;
  fat::fatEntry(geometry_, fat::kFirstCluster, block, offset);
  fat::fatEntry(geometry_, limit - 1, lastBlock, offset);

  while (block <= lastBlock) {
    auto count = static_cast<uint32_t>(std::min<uint64_t>(perRead, lastBlock - block + 1));
    auto held = co_await reader.read(block, count);
    if (!held) {
      co_return false;
    }

    // The clusters whose entries this read holds, less the two reserved ones at the table's start
    // and the unused ones past the volume's end.
    auto base = static_cast<uint32_t>(block - geometry_.firstFatBlock) * perBlock;
    auto from = std::max(base, fat::kFirstCluster);
    auto to = std::min(base + count * perBlock, limit);
    for (auto cluster = from; cluster < to; ++cluster) {
      if (fat::readEntry(held.data(), (cluster - base) * 4) == fat::kFreeCluster) {
        ++free;
      }
    }

    block += count;
  }

  // Worth logging when the volume disagrees with itself, since it reveals a volume another system
  // left dirty that nothing else would detect.
  if (hints_.freeCount && (hints_.freeCount != fat::kUnknownHint) && (hints_.freeCount != free)) {
    base::logWarning("The free-cluster hint says %llu but the table says %llu.",
                     static_cast<unsigned long long>(hints_.freeCount),
                     static_cast<unsigned long long>(free));
  }

  freeClusters_ = free;
  countedFree_ = true;
  co_return true;
}

base::Async<bool> FatFormat::space(Reader &reader, Space &into) {
  // Counted under the lock, so a modification cannot change the table partway through the count
  // and leave it wrong for the rest of the mount. Once counted, it is maintained.
  if (!countedFree_) {
    auto guard = co_await changing(reader).lock();
    if (!co_await countFree(reader)) {
      co_return false;
    }
  }

  // The format's block is the cluster, not the device sector: callers multiply blocks by block size
  // to get bytes, which would be off by the sectors-per-cluster factor if this reported sectors.
  into.blockSize = geometry_.bytesPerCluster();
  into.totalBlocks = geometry_.clusterCount;
  into.freeBlocks = freeClusters_;

  // FAT has no file count: there is no file table, since a directory is just a chain of records, so
  // counting would mean walking the whole tree.
  into.files = 0;
  co_return true;
}

base::Async<bool> FatFormat::setEntry(Reader &reader, uint32_t cluster, uint32_t value) {
  uint64_t block = 0;
  uint32_t offset = 0;
  fat::fatEntry(geometry_, cluster, block, offset);

  auto held = co_await reader.read(block, 1);
  if (!held) {
    co_return false;
  }

  fat::writeEntry(held.data(), offset, value);

  // Every FAT copy: volumes keep several so torn writes can be recovered, which only works if every
  // write reaches all of them.
  for (uint32_t copy = 0; copy < geometry_.fatCount; ++copy) {
    if (!co_await reader.write(geometry_.mirrorOf(block, copy), 1, held)) {
      co_return false;
    }
  }

  co_return true;
}

base::Async<FatFormat::TableBlock *> FatFormat::tableBlock(Reader &reader, TableEdit &edit,
                                                           uint64_t block) {
  if (auto found = edit.find(block); found != edit.end()) {
    co_return &found->second;
  }

  auto held = co_await reader.read(block, 1);
  if (!held) {
    co_return nullptr;
  }

  // std::map, so the pointer stays valid as other blocks are added.
  auto &added = edit[block];
  added.bytes.assign(held.data(), held.data() + geometry_.bytesPerBlock);
  co_return &added;
}

base::Async<bool> FatFormat::writeTableBlocks(Reader &reader, TableEdit &edit,
                                              const std::vector<uint64_t> &blocks) {
  if (blocks.empty()) {
    co_return true;
  }

  auto buffer = co_await reader.buffer();
  if (!buffer) {
    co_return false;
  }

  auto size = geometry_.bytesPerBlock;
  auto most = static_cast<uint32_t>(reader.bufferSize() / size);
  for (size_t index = 0; index < blocks.size();) {
    // A run of consecutive blocks, as allocating from contiguous free space changes, in one
    // transfer per copy.
    auto first = blocks[index];
    uint32_t count = 0;
    while ((index + count < blocks.size()) && (count < most) &&
           (blocks[index + count] == first + count)) {
      memcpy(buffer.data() + size_t{count} * size, edit[first + count].bytes.data(), size);
      ++count;
    }

    // Every FAT copy: volumes keep several so torn writes can be recovered, which only works if
    // every write reaches all of them.
    for (uint32_t copy = 0; copy < geometry_.fatCount; ++copy) {
      if (!co_await reader.write(geometry_.mirrorOf(first, copy), count, buffer)) {
        co_return false;
      }
    }

    index += count;
  }

  co_return true;
}

base::Async<bool> FatFormat::writeTable(Reader &reader, TableEdit &edit, uint64_t last) {
  std::vector<uint64_t> blocks;
  auto lastChanged = false;
  for (const auto &[block, contents] : edit) {
    if (!contents.changed) {
      continue;
    }

    if (block == last) {
      lastChanged = true;
    } else {
      blocks.push_back(block);
    }
  }

  // Separately, even when it is next to the others: the blocks of one transfer can reach the medium
  // in any order, and this one must not arrive before them.
  if (!co_await writeTableBlocks(reader, edit, blocks)) {
    co_return false;
  }

  co_return !lastChanged || co_await writeTableBlocks(reader, edit, {last});
}

base::Async<bool> FatFormat::readHints(Reader &reader) {
  if (!hintsRead_ && geometry_.fsInfoBlock) {
    auto held = co_await reader.read(geometry_.fsInfoBlock, 1);
    if (held) {
      fat::readFreeHints(held.data(), geometry_.bytesPerBlock, hints_);
    }
  }

  hintsRead_ = true;
  co_return true;
}

base::Async<bool> FatFormat::appendClusters(Reader &reader, uint32_t after, size_t count,
                                            std::vector<uint32_t> &taken) {
  taken.clear();
  if (!count) {
    co_return true;
  }

  // Checked before anything is written, so a request the volume cannot satisfy fails cleanly
  // rather than leaving part of what it asked for allocated. The hints first, so counting can
  // compare the volume's figure with its own.
  (void)co_await readHints(reader);
  if (!co_await countFree(reader)) {
    co_return false;
  }

  if (count > freeClusters_) {
    desktop::base::logWarning("%zu clusters were asked for and the volume has %llu free.", count,
                              static_cast<unsigned long long>(freeClusters_));
    co_return false;
  }

  // Starting where the volume last reported free space, wrapping once. The hint is only a starting
  // point; the table, which this reads, is authoritative.
  auto limit = fat::kFirstCluster + geometry_.clusterCount;
  auto cluster = hints_.nextFree;
  if ((cluster < fat::kFirstCluster) || (cluster >= limit)) {
    cluster = fat::kFirstCluster;
  }

  // Each free cluster found becomes the end of the new chain, and the one before it points to it.
  // Only in memory: nothing reaches the volume until every cluster has been found.
  TableEdit edit;
  for (uint32_t looked = 0; (looked < geometry_.clusterCount) && (taken.size() < count);) {
    uint64_t block = 0;
    uint32_t offset = 0;
    fat::fatEntry(geometry_, cluster, block, offset);

    auto *table = co_await tableBlock(reader, edit, block);
    if (!table) {
      co_return false;
    }

    for (; (offset < geometry_.bytesPerBlock) && (cluster < limit) &&
           (looked < geometry_.clusterCount) && (taken.size() < count);
         offset += 4, ++cluster, ++looked) {
      if (fat::readEntry(table->bytes.data(), offset) != fat::kFreeCluster) {
        continue;
      }

      fat::writeEntry(table->bytes.data(), offset, fat::kEndOfChain);
      table->changed = true;

      // The previous cluster's block is in the edit: it changed when that cluster was taken.
      if (!taken.empty()) {
        uint64_t previousBlock = 0;
        uint32_t previousOffset = 0;
        fat::fatEntry(geometry_, taken.back(), previousBlock, previousOffset);
        fat::writeEntry(edit[previousBlock].bytes.data(), previousOffset, cluster);
      }

      taken.push_back(cluster);
    }

    // A block passed over unchanged is not kept, so a long search holds only what it will write.
    if (!table->changed) {
      edit.erase(block);
    }

    if (cluster >= limit) {
      cluster = fat::kFirstCluster;
    }
  }

  if (taken.size() < count) {
    desktop::base::logError("The free-cluster count said %llu but the table has %zu.",
                            static_cast<unsigned long long>(freeClusters_), taken.size());
    countedFree_ = false;
    taken.clear();
    co_return false;
  }

  // The link from the existing chain, which makes the new clusters part of it.
  uint64_t linkBlock = ~uint64_t{0};
  if (after) {
    uint32_t offset = 0;
    fat::fatEntry(geometry_, after, linkBlock, offset);
    auto *table = co_await tableBlock(reader, edit, linkBlock);
    if (!table) {
      taken.clear();
      co_return false;
    }

    fat::writeEntry(table->bytes.data(), offset, taken.front());
    table->changed = true;
  }

  // Cleared before anything can read them. They hold whatever was written before, likely a deleted
  // file's data, which must not be exposed. This also makes the unwritten part of a file read as
  // zeros. A run of consecutive clusters is one request.
  for (size_t index = 0; index < taken.size();) {
    size_t run = 1;
    while ((index + run < taken.size()) && (taken[index + run] == taken[index] + run)) {
      ++run;
    }

    if (!co_await reader.zero(geometry_.blockOf(taken[index]),
                              static_cast<uint32_t>(run * geometry_.blocksPerCluster))) {
      taken.clear();
      co_return false;
    }
    index += run;
  }

  // The new chain first and the link last, so a crash between them leaves orphaned clusters rather
  // than a file reaching clusters the table still records as free.
  if (!co_await writeTable(reader, edit, linkBlock)) {
    // Some of the table may have been written, so the count is no longer known.
    countedFree_ = false;
    taken.clear();
    co_return false;
  }

  freeClusters_ -= taken.size();
  hints_.nextFree = (taken.back() + 1 < limit) ? taken.back() + 1 : fat::kFirstCluster;
  hintsDirty_ = true;
  co_return true;
}

base::Async<bool> FatFormat::freeChain(Reader &reader, uint32_t from) {
  (void)co_await readHints(reader);

  TableEdit edit;
  uint64_t freed = 0;
  auto lowest = from;
  for (auto cluster = from; geometry_.holds(cluster);) {
    uint64_t block = 0;
    uint32_t offset = 0;
    fat::fatEntry(geometry_, cluster, block, offset);

    auto *table = co_await tableBlock(reader, edit, block);
    if (!table) {
      co_return false;
    }

    // A free entry is not part of any chain. It is also what a chain that loops back finds at a
    // cluster already freed here, which ends the walk.
    auto next = fat::readEntry(table->bytes.data(), offset);
    if (next == fat::kFreeCluster) {
      break;
    }

    fat::writeEntry(table->bytes.data(), offset, fat::kFreeCluster);
    table->changed = true;
    ++freed;
    lowest = std::min(lowest, cluster);

    if ((next >= fat::kEndOfChain) || (next == fat::kBadCluster)) {
      break;
    }

    cluster = next;
  }

  // Whatever pointed to the chain already does not, so the order of these writes does not matter.
  if (!co_await writeTable(reader, edit, ~uint64_t{0})) {
    countedFree_ = false;
    co_return false;
  }

  if (countedFree_) {
    freeClusters_ += freed;
  } else if (hints_.freeCount != fat::kUnknownHint) {
    hints_.freeCount += static_cast<uint32_t>(freed);
  }

  hints_.nextFree = lowest;
  hintsDirty_ = true;
  co_return true;
}

base::Async<bool> FatFormat::extendChain(Reader &reader, uint32_t &first, size_t clusters) {
  size_t held = 0;
  uint32_t last = 0;
  if (first) {
    auto chain = co_await chainOf(reader, first);
    if (!chain) {
      co_return false;
    }

    held = chain->size();
    last = chain->empty() ? 0 : chain->back();
  }

  if (held >= clusters) {
    co_return true;
  }

  std::vector<uint32_t> taken;
  if (!co_await appendClusters(reader, last, clusters - held, taken)) {
    co_return false;
  }

  // The cached chain grows rather than being walked again, which for a file written in pieces
  // would read its whole table each time.
  if (!first) {
    first = taken.front();
    forgetChain(first);
    chains_.emplace_back(first, std::make_shared<std::vector<uint32_t>>(std::move(taken)));
  } else if (auto *chain = changeChain(first)) {
    chain->insert(chain->end(), taken.begin(), taken.end());
  }

  co_return true;
}

base::Async<bool> FatFormat::makeDotRecords(Reader &reader, uint32_t cluster, Inode parent,
                                            uint64_t modified) {
  auto scratch = co_await reader.read(geometry_.blockOf(cluster), 1);
  if (!scratch) {
    co_return false;
  }

  // Cleared first, since everything after the two records below marks the directory's end, and the
  // cluster holds old data.
  memset(scratch.data(), 0, geometry_.bytesPerBlock);

  fat::Name self;
  fat::Name up;
  memset(self.shortName, ' ', sizeof(self.shortName));
  memset(up.shortName, ' ', sizeof(up.shortName));
  self.shortName[0] = '.';
  up.shortName[0] = '.';
  up.shortName[1] = '.';

  // The root has no cluster number here; it is written as zero, the convention readers expect,
  // rather than the root's actual first cluster.
  auto above = (parent == root()) ? fat::kFreeCluster : static_cast<uint32_t>(parent);

  if (!fat::writeRecords(scratch.data(), geometry_.bytesPerBlock, self, cluster, 0, true, false,
                         modified) ||
      !fat::writeRecords(scratch.data() + fat::kRecordSize,
                         geometry_.bytesPerBlock - fat::kRecordSize, up, above, 0, true, false,
                         modified)) {
    co_return false;
  }

  for (uint32_t block = 0; block < geometry_.blocksPerCluster; ++block) {
    if (!co_await reader.write(geometry_.blockOf(cluster) + block, 1, scratch)) {
      co_return false;
    }

    // Only the first block holds the two records; the rest of the cluster is the zeros already in
    // the buffer.
    if (!block) {
      memset(scratch.data(), 0, geometry_.bytesPerBlock);
    }
  }

  co_return true;
}

base::Async<bool> FatFormat::saveHints(Reader &reader) {
  if (!hintsDirty_ || !geometry_.fsInfoBlock) {
    co_return true;
  }

  // Once counted, the count is the table's, which also corrects a stale figure another system left.
  if (countedFree_) {
    hints_.freeCount = static_cast<uint32_t>(freeClusters_);
  }

  auto held = co_await reader.read(geometry_.fsInfoBlock, 1);
  if (held && fat::writeFreeHints(held.data(), geometry_.bytesPerBlock, hints_)) {
    // Not checked. A lost hint only means the next search starts in the wrong place, which is no
    // reason to fail the write.
    (void)co_await reader.write(geometry_.fsInfoBlock, 1, held);
  }

  hintsDirty_ = false;
  co_return true;
}

base::Async<bool> FatFormat::makeRoom(Reader &reader, Inode directory, unsigned count,
                                      uint32_t &first) {
  auto perCluster = geometry_.recordsPerCluster();
  auto perBlock = geometry_.bytesPerBlock / fat::kRecordSize;

  auto chain = co_await chainOf(reader, directory);
  if (!chain || chain->empty()) {
    co_return false;
  }

  // A contiguous run of free records, as left by deleted names or at the end of the directory. It
  // must be contiguous since a name's records are read as one.
  uint32_t run = 0;
  uint32_t at = 0;
  auto total = static_cast<uint32_t>(chain->size()) * perCluster;

  for (uint32_t index = 0; index < total; ++index) {
    auto cluster = index / perCluster;
    auto within = index % perCluster;
    auto block = geometry_.blockOf((*chain)[cluster]) + within / perBlock;

    auto held = co_await reader.read(block, 1);
    if (!held) {
      co_return false;
    }

    const auto *record = held.data() + (within % perBlock) * fat::kRecordSize;

    // Everything from the end-of-directory marker on is free, with any free records just before
    // it, so a directory with room after its last name needs no allocation.
    if (fat::recordEndsDirectory(record)) {
      if (!run) {
        at = index;
      }
      run = total - at;
      break;
    }

    if (fat::recordIsFree(record)) {
      if (!run) {
        at = index;
      }

      if (++run == count) {
        first = at;
        co_return true;
      }
    } else {
      run = 0;
    }
  }
  if (run >= count) {
    first = at;
    co_return true;
  }

  // No room, so the run that reaches the directory's end, from its end-of-directory marker or the
  // free records last in it, or none, goes on into clusters added to it. Not at the first added
  // cluster: an end-of-directory marker left before the run would end the directory there, and
  // nothing would find the name. A long name can need more than one cluster. A directory's length
  // is its chain, so nothing else needs updating.
  if (!run) {
    at = total;
  }
  auto growing = static_cast<uint32_t>(directory);
  auto wanted = chain->size() + (count - run + perCluster - 1) / perCluster;
  if (!co_await extendChain(reader, growing, wanted)) {
    co_return false;
  }

  // The added clusters are already cleared, as every allocated cluster is, and a directory's space
  // after its last name must be end-of-directory markers, which are zeros.
  auto grown = co_await chainOf(reader, directory);
  if (!grown || (grown->size() < wanted)) {
    co_return false;
  }

  first = at;
  co_return true;
}

base::Async<bool> FatFormat::allocate(Reader &reader, const Place &file, uint64_t offset,
                                      uint64_t length, uint64_t modified, Entry &into) {
  if (reader.readOnly()) {
    co_return false;
  }

  auto guard = co_await changing(reader).lock();
  auto found = co_await target(reader, file);
  if (!found.found || found.entry.directory) {
    co_return false;
  }

  auto end = offset + length;
  if (end < offset) {
    co_return false;
  }

  // This does not lengthen the file. Requests cover whole pages, since the cache is page-granular,
  // and a file's last page extends past its last byte, so taking a length from a request would
  // round the file up to a page boundary. The length is what setSize was given; this only allocates
  // space for bytes within it.
  auto size = found.entry.size;
  if (end > size) {
    end = size;
  }

  auto perCluster = geometry_.bytesPerCluster();
  auto wanted = static_cast<size_t>((end + perCluster - 1) / perCluster);
  auto first = found.entry.cluster;

  if (wanted && !co_await extendChain(reader, first, wanted)) {
    co_return false;
  }

  // A file with no clusters now has one, which changes its identity: FAT identifies a file by its
  // first cluster. The record must be updated before anything else can find it.
  auto chain = co_await chainOf(reader, first);
  if (!chain || (chain->size() < wanted)) {
    co_return false;
  }

  if (!co_await writeRecord(reader, file, found, first, size, modified)) {
    co_return false;
  }

  into = entryOf(file, found, first, size, modified);
  co_return true;
}

base::Async<SystemCallError> FatFormat::truncate(Reader &reader, const Place &file, uint64_t size,
                                                 uint64_t modified, Entry &into) {
  if (reader.readOnly()) {
    co_return SystemCallError::kAccessDenied;
  }
  // A record holds a length of 32 bits.
  if (size > 0xffffffff) {
    co_return SystemCallError::kInvalid;
  }

  auto guard = co_await changing(reader).lock();
  auto found = co_await target(reader, file);
  if (!found.found || found.entry.directory) {
    co_return SystemCallError::kUnexpected;
  }

  auto perCluster = geometry_.bytesPerCluster();
  auto wanted = static_cast<size_t>((size + perCluster - 1) / perCluster);
  auto first = found.entry.cluster;

  auto chain = co_await chainOf(reader, first);
  if (!chain) {
    co_return SystemCallError::kUnexpected;
  }

  if (chain->size() < wanted) {
    // The slack at the end of the file's existing allocation, which is about to become part of the
    // file.
    //
    // Newly allocated clusters are cleared, so everything the file grows into reads as zeros,
    // except the cluster where the old length ended, which was allocated long ago and still holds
    // old data. That tail is cleared here.
    auto tail = found.entry.size % perCluster;
    if (tail && !chain->empty()) {
      auto blockSize = geometry_.bytesPerBlock;
      auto last = (*chain)[chain->size() - 1];
      auto within = static_cast<uint32_t>(tail % blockSize);
      auto block = static_cast<uint32_t>(tail / blockSize);

      // The block containing the length is read, cleared from that byte, and written back; the
      // remaining whole blocks of the cluster are simply cleared.
      if (within) {
        auto held = co_await reader.read(geometry_.blockOf(last) + block, 1);
        if (!held) {
          co_return SystemCallError::kUnexpected;
        }

        memset(held.data() + within, 0, blockSize - within);
        if (!co_await reader.write(geometry_.blockOf(last) + block, 1, held)) {
          co_return SystemCallError::kUnexpected;
        }

        ++block;
      }

      if ((block < geometry_.blocksPerCluster) &&
          !co_await reader.zero(geometry_.blockOf(last) + block,
                                geometry_.blocksPerCluster - block)) {
        co_return SystemCallError::kUnexpected;
      }
    }

    // Released first, so the cache's chain grows in place rather than being copied.
    chain = nullptr;
    if (!co_await extendChain(reader, first, wanted)) {
      co_return SystemCallError::kNoMemory;
    }
  } else if (chain->size() > wanted) {
    // Clusters past the new length are freed, and the one before them becomes the chain's end. A
    // file truncated to zero loses its first cluster too, so it has none rather than an empty one.
    auto from = (*chain)[wanted];
    auto end = wanted ? (*chain)[wanted - 1] : fat::kFreeCluster;
    chain = nullptr;
    if (wanted) {
      if (!co_await setEntry(reader, end, fat::kEndOfChain)) {
        co_return SystemCallError::kUnexpected;
      }
    } else {
      // The record lets go of the chain before it is freed, as remove() does, so a crash between
      // the two loses the clusters rather than leaving a record that names free ones.
      first = fat::kFreeCluster;
      if (!co_await writeRecord(reader, file, found, first, size, modified)) {
        co_return SystemCallError::kUnexpected;
      }
    }

    if (!co_await freeChain(reader, from)) {
      co_return SystemCallError::kUnexpected;
    }

    if (!wanted) {
      forgetChain(found.entry.cluster);
    } else if (auto *kept = changeChain(first)) {
      kept->resize(wanted);
    }
  }

  if (!co_await writeRecord(reader, file, found, first, size, modified)) {
    co_return SystemCallError::kUnexpected;
  }

  into = entryOf(file, found, first, size, modified);
  co_return SystemCallError::kSuccess;
}

// Only a file's owner write bit has anywhere to go, the read-only attribute; the rest is what
// modeOf says whatever was asked. An orphan has no record and keeps nothing.
base::Async<SystemCallError> FatFormat::setMode(Reader &reader, const Place &place, uint16_t mode,
                                                Entry &into) {
  if (reader.readOnly()) {
    co_return SystemCallError::kAccessDenied;
  }

  auto guard = co_await changing(reader).lock();
  auto found = co_await target(reader, place);
  if (!found.found) {
    co_return SystemCallError::kUnexpected;
  }

  auto readOnly = !found.entry.directory && !(mode & kOwnerWrite);
  if (!found.orphan && (readOnly != found.entry.readOnly)) {
    auto update = [readOnly](uint8_t *record, uint32_t) {
      fat::setRecordReadOnly(record, readOnly);
    };
    auto records = co_await chainOf(reader, place.directory);
    if (!records || !co_await editRecords(reader, records,
                                          found.entry.first + found.entry.records - 1, 1, update)) {
      co_return SystemCallError::kUnexpected;
    }
    found.entry.readOnly = readOnly;
  }

  if (found.entry.directory) {
    into = Entry{.name = place.name,
                 .inode = found.entry.cluster,
                 .kind = Kind::kDirectory,
                 .mode = modeOf(true, false),
                 .modified = found.entry.modified};
  } else {
    into = entryOf(place, found, found.entry.cluster, found.entry.size, found.entry.modified);
  }
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> FatFormat::setModified(Reader &reader, const Place &place,
                                                    uint64_t modified, Entry &into) {
  if (reader.readOnly()) {
    co_return SystemCallError::kAccessDenied;
  }

  auto guard = co_await changing(reader).lock();
  auto found = co_await target(reader, place);
  if (!found.found) {
    co_return SystemCallError::kUnexpected;
  }

  // An orphan's time is kept in memory, at full precision, since no record holds it.
  if (found.orphan) {
    found.orphan->modified = modified;
    into = entryOf(place, found, found.entry.cluster, found.entry.size, modified);
    co_return SystemCallError::kSuccess;
  }

  auto directory = place.directory;
  const auto &name = place.name;

  auto update = [&](uint8_t *record, uint32_t) {
    fat::updateRecord(record, found.entry.cluster, found.entry.size, modified);
  };

  auto records = co_await chainOf(reader, directory);
  if (!records || !co_await editRecords(reader, records,
                                        found.entry.first + found.entry.records - 1, 1, update)) {
    co_return SystemCallError::kUnexpected;
  }

  // Decode what was stored rather than echoing the request: FAT records two-second precision and
  // callers should observe that native value immediately, not only after the next mount.
  std::vector<Entry> refreshed;
  if (co_await list(reader, directory, refreshed) != SystemCallError::kSuccess) {
    co_return SystemCallError::kUnexpected;
  }
  for (auto &entry : refreshed) {
    if (filesystem::sameName(entry.name, name)) {
      into = std::move(entry);
      co_return SystemCallError::kSuccess;
    }
  }

  co_return SystemCallError::kUnexpected;
}

base::Async<bool> FatFormat::nameFor(Reader &reader, Inode directory, const std::string &name,
                                     fat::Name &into) {
  // The name itself is tried first, which works when it already fits 8.3 and keeps the volume
  // readable by systems without long-name support.
  std::vector<Entry> listed;
  if (co_await list(reader, directory, listed) != SystemCallError::kSuccess) {
    co_return false;
  }

  for (unsigned tail = 0; tail <= kMaximumTail; ++tail) {
    into = fat::Name();
    if (!fat::encodeName(name, tail, into)) {
      continue;
    }

    auto taken = false;
    for (const auto &entry : listed) {
      fat::Name theirs;
      if (fat::encodeName(entry.name, 0, theirs) &&
          !memcmp(theirs.shortName, into.shortName, sizeof(theirs.shortName))) {
        taken = true;
        break;
      }
    }

    if (!taken) {
      co_return true;
    }
  }

  into = fat::Name();
  co_return false;
}

base::Async<SystemCallError> FatFormat::rename(Reader &reader, Inode directory,
                                               const std::string &name, Inode into,
                                               const std::string &to, bool replace, Entry &renamed,
                                               Inode &displaced) {
  (void)displaced;
  if (reader.readOnly()) {
    co_return SystemCallError::kAccessDenied;
  }
  if (replace) {
    co_return SystemCallError::kNoCall;
  }

  auto guard = co_await changing(reader).lock();
  auto found = co_await locate(reader, directory, name);
  if (!found.found) {
    co_return SystemCallError::kNotFound;
  }

  auto existing = co_await locate(reader, into, to);
  if (existing.found) {
    co_return SystemCallError::kExists;
  }

  fat::Name encoded;
  if (!co_await nameFor(reader, into, to, encoded)) {
    co_return SystemCallError::kBadFormat;
  }

  // New records are written before old ones are deleted, so a crash between them leaves two names
  // for one file, which is still readable, rather than none, which would orphan the file.
  uint32_t first = 0;
  if (!co_await makeRoom(reader, into, encoded.records, first)) {
    co_return SystemCallError::kNoMemory;
  }

  std::vector<uint8_t> run(encoded.records * fat::kRecordSize);
  if (!fat::writeRecords(run.data(), run.size(), encoded, found.entry.cluster, found.entry.size,
                         found.entry.directory, found.entry.readOnly, found.entry.modified)) {
    co_return SystemCallError::kUnexpected;
  }

  auto place = [&](uint8_t *record, uint32_t index) {
    memcpy(record, run.data() + index * fat::kRecordSize, fat::kRecordSize);
  };

  auto records = co_await chainOf(reader, into);
  if (!records || !co_await editRecords(reader, records, first, encoded.records, place)) {
    co_return SystemCallError::kUnexpected;
  }

  // The source's chain is read after the destination's change, which for a rename within one
  // directory may have grown it.
  auto erase = [](uint8_t *record, uint32_t) { fat::deleteRecords(record, fat::kRecordSize, 1); };
  records = co_await chainOf(reader, directory);
  if (!records ||
      !co_await editRecords(reader, records, found.entry.first, found.entry.records, erase)) {
    co_return SystemCallError::kUnexpected;
  }

  // A directory's ".." record, its second, names its parent: zero for the root, as makeDotRecords
  // writes it. Last, so a crash before it leaves a directory listed in its new parent that still
  // leads up to its old one, which a checker such as fsck.fat repairs.
  if (found.entry.directory && (into != directory)) {
    auto above = (into == root()) ? fat::kFreeCluster : static_cast<uint32_t>(into);
    auto point = [above](uint8_t *record, uint32_t) { fat::setRecordCluster(record, above); };
    auto inside = co_await chainOf(reader, found.entry.cluster);
    if (!inside || !co_await editRecords(reader, inside, 1, 1, point)) {
      co_return SystemCallError::kUnexpected;
    }
  }

  renamed = Entry{.name = to,
                  .inode = found.entry.cluster,
                  .size = found.entry.size,
                  .kind = found.entry.directory ? Kind::kDirectory : Kind::kFile,
                  .allocated = found.entry.directory ? 0 : clustersOf(found.entry.size),
                  .mode = modeOf(found.entry.directory, found.entry.readOnly),
                  .modified = found.entry.modified};
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> FatFormat::create(Reader &reader, Inode directory,
                                               const std::string &name, bool isDirectory,
                                               uint16_t mode, uint64_t modified, Entry &into) {
  auto readOnly = !isDirectory && !(mode & kOwnerWrite);
  if (reader.readOnly()) {
    co_return SystemCallError::kAccessDenied;
  }

  auto guard = co_await changing(reader).lock();
  auto existing = co_await locate(reader, directory, name);
  if (existing.found) {
    co_return SystemCallError::kExists;
  }

  fat::Name encoded;
  if (!co_await nameFor(reader, directory, name, encoded)) {
    co_return SystemCallError::kBadFormat;
  }

  // A directory needs a cluster from creation, since its contents are its chain and an empty chain
  // cannot be read. A file gets none until written.
  uint32_t cluster = fat::kFreeCluster;
  if (isDirectory) {
    std::vector<uint32_t> taken;
    if (!co_await appendClusters(reader, 0, 1, taken)) {
      co_return SystemCallError::kNoMemory;
    }
    cluster = taken.front();
  }

  uint32_t first = 0;
  if (!co_await makeRoom(reader, directory, encoded.records, first)) {
    if (cluster) {
      (void)co_await freeChain(reader, cluster);
    }

    co_return SystemCallError::kNoMemory;
  }

  std::vector<uint8_t> run(encoded.records * fat::kRecordSize);
  if (!fat::writeRecords(run.data(), run.size(), encoded, cluster, 0, isDirectory, readOnly,
                         modified)) {
    co_return SystemCallError::kUnexpected;
  }

  auto place = [&](uint8_t *record, uint32_t index) {
    memcpy(record, run.data() + index * fat::kRecordSize, fat::kRecordSize);
  };

  auto chain = co_await chainOf(reader, directory);
  if (!chain || !co_await editRecords(reader, chain, first, encoded.records, place)) {
    co_return SystemCallError::kUnexpected;
  }

  if (isDirectory && !co_await makeDotRecords(reader, cluster, directory, modified)) {
    co_return SystemCallError::kUnexpected;
  }

  into = Entry{.name = name,
               .inode = cluster,
               .size = 0,
               .kind = isDirectory ? Kind::kDirectory : Kind::kFile,
               .mode = modeOf(isDirectory, readOnly),
               .modified = modified};
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> FatFormat::remove(Reader &reader, Inode directory,
                                               const std::string &name) {
  if (reader.readOnly()) {
    co_return SystemCallError::kAccessDenied;
  }

  auto guard = co_await changing(reader).lock();
  auto found = co_await locate(reader, directory, name);
  if (!found.found) {
    co_return SystemCallError::kNotFound;
  }

  // A non-empty directory is refused rather than emptied. Its contents are for their owners to
  // remove, and removing them here would leave open handles looking at reallocated clusters.
  if (found.entry.directory) {
    std::vector<Entry> held;
    if (co_await list(reader, found.entry.cluster, held) != SystemCallError::kSuccess) {
      co_return SystemCallError::kUnexpected;
    }

    if (!held.empty()) {
      co_return SystemCallError::kNotReady;
    }
  }

  auto erase = [](uint8_t *record, uint32_t) { fat::deleteRecords(record, fat::kRecordSize, 1); };

  auto chain = co_await chainOf(reader, directory);
  if (!chain ||
      !co_await editRecords(reader, chain, found.entry.first, found.entry.records, erase)) {
    co_return SystemCallError::kUnexpected;
  }

  if (found.entry.cluster) {
    if (!co_await freeChain(reader, found.entry.cluster)) {
      co_return SystemCallError::kUnexpected;
    }

    forgetChain(found.entry.cluster);
  }

  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> FatFormat::orphan(Reader &reader, Inode directory,
                                               const std::string &name, Inode &into) {
  if (reader.readOnly()) {
    co_return SystemCallError::kAccessDenied;
  }

  auto guard = co_await changing(reader).lock();
  auto found = co_await locate(reader, directory, name);
  if (!found.found || found.entry.directory) {
    co_return SystemCallError::kUnexpected;
  }

  auto erase = [](uint8_t *record, uint32_t) { fat::deleteRecords(record, fat::kRecordSize, 1); };

  auto chain = co_await chainOf(reader, directory);
  if (!chain ||
      !co_await editRecords(reader, chain, found.entry.first, found.entry.records, erase)) {
    co_return SystemCallError::kUnexpected;
  }

  into = kOrphanInode | ++orphansMade_;
  orphans_[into] = Orphan{found.entry.cluster, found.entry.size, found.entry.modified};
  co_return SystemCallError::kSuccess;
}

base::Async<bool> FatFormat::release(Reader &reader, Inode orphan) {
  if (reader.readOnly()) {
    co_return false;
  }

  auto guard = co_await changing(reader).lock();
  auto at = orphans_.find(orphan);
  if (at == orphans_.end()) {
    co_return false;
  }

  auto cluster = at->second.cluster;
  orphans_.erase(at);
  if (cluster) {
    if (!co_await freeChain(reader, cluster)) {
      co_return false;
    }

    forgetChain(cluster);
  }

  co_return true;
}

base::Async<SystemCallError> FatFormat::setLabel(Reader &reader, const std::string &label,
                                                 uint64_t when) {
  if (reader.readOnly()) {
    co_return SystemCallError::kNoCall;
  }
  uint8_t encoded[fat::kLabelSize];
  if (!fat::encodeLabel(label, encoded)) {
    co_return SystemCallError::kInvalid;
  }

  auto guard = co_await changing(reader).lock();
  fat::Scanner scanner;
  std::vector<fat::Entry> records;
  if (!co_await scan(reader, root(), scanner, records)) {
    co_return SystemCallError::kUnexpected;
  }

  // The root directory's record first, since it is what names the volume wherever the two differ.
  auto at = scanner.labelRecord();
  if (!label.empty() && !at) {
    uint32_t first = 0;
    if (!co_await makeRoom(reader, root(), 1, first)) {
      co_return SystemCallError::kNoMemory;
    }
    at = first;
  }
  if (at) {
    auto edit = [&](uint8_t *record, uint32_t) {
      if (label.empty()) {
        fat::deleteRecords(record, fat::kRecordSize, 1);
      } else {
        fat::writeLabelRecord(record, encoded, when);
      }
    };
    auto chain = co_await chainOf(reader, root());
    if (!chain || !co_await editRecords(reader, chain, *at, 1, edit)) {
      co_return SystemCallError::kUnexpected;
    }
  }
  std::string shown(reinterpret_cast<const char *>(encoded), sizeof(encoded));
  shown.erase(shown.find_last_not_of(' ') + 1);
  label_ = shown;

  // Then the boot block's copy, and its backup's, unless that is another volume's.
  std::vector<uint64_t> copies{0};
  if (geometry_.backupBlock) {
    copies.push_back(geometry_.backupBlock);
  }
  for (auto block : copies) {
    auto held = co_await reader.read(block, 1);
    if (!held) {
      co_return SystemCallError::kUnexpected;
    }
    fat::Geometry geometry;
    const char *error = nullptr;
    if (!fat::readGeometry(held.data(), geometry_.bytesPerBlock, geometry, error) ||
        (geometry.volumeSerial != geometry_.volumeSerial)) {
      continue;
    }
    fat::writeBootLabel(held.data(), encoded);
    if (!co_await reader.write(block, 1, held)) {
      co_return SystemCallError::kUnexpected;
    }
  }
  co_return co_await reader.flush() ? SystemCallError::kSuccess : SystemCallError::kUnexpected;
}

base::Async<bool> FatFormat::commit(Reader &reader) {
  if (reader.readOnly()) {
    co_return true;
  }

  auto guard = co_await changing(reader).lock();
  co_return co_await saveHints(reader);
}

} // namespace desktop::filesystem
