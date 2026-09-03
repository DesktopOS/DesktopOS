/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   FAT32 as a file system format
 *   Desktop Core Program
 **********************************************************/
#include "fatformat.h"

#include <base/log.h>
#include <filesystem/name.h>
#include <stdio.h>
#include <string.h>

namespace desktop::filesystem {
namespace {

// A chain longer than this is a volume whose file allocation table loops, which is the one way a
// corrupt table can be made to cost this process everything it has rather than one bad answer.
constexpr size_t kMaximumChain = 1u << 22;

// How many "~n" short names are tried before a name is refused. A directory holding a hundred names
// that differ only past the sixth character is one nothing has written here; giving up is better
// than a search that grows with the directory.
constexpr unsigned kMaximumTail = 99;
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

  // The block size the volume reports and the one the boot block claims are two writers' opinions
  // of the same number, and a volume where they disagree is not one to read either way round.
  if (geometry_.bytesPerBlock != reader.blockSize()) {
    desktop::base::logWarning("A volume says %u bytes to a block and its boot block says %u.",
                              reader.blockSize(), geometry_.bytesPerBlock);
    co_return false;
  }

  if (geometry_.bytesPerCluster() > reader.bufferSize()) {
    desktop::base::logWarning(
        "A volume has clusters of %u bytes, which is more than one read moves.",
        geometry_.bytesPerCluster());
    co_return false;
  }

  // The weaker of the two labels. The record in the root directory is what a rename rewrites, so it
  // wins -- and it is found where the root is listed, which mounting does next.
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

  // A file of no length is written with no first cluster, which is not a broken chain but an empty
  // one.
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

      // One block of the table holds a run of consecutive entries, and a chain laid out in order
      // walks that run -- so the common case reads the table once per several hundred clusters.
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

  auto shared = std::make_shared<const std::vector<uint32_t>>(std::move(chain));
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

base::Async<bool> FatFormat::list(Reader &reader, Inode directory, std::vector<Entry> &into) {
  auto chain = co_await chainOf(reader, directory);
  if (!chain || chain->empty()) {
    desktop::base::logWarning("A directory occupies no clusters.");
    co_return false;
  }

  auto perCluster = geometry_.bytesPerCluster();
  auto perBlock = geometry_.bytesPerBlock;
  fat::Scanner scanner;
  std::vector<fat::Entry> records;
  auto ended = false;

  for (auto cluster : *chain) {
    if (ended) {
      break;
    }

    // A cluster larger than one buffer is read in pieces, and a scanner spanning them is what makes
    // a long name split across the boundary still decode.
    for (uint32_t done = 0; done < perCluster;) {
      auto want = perCluster - done;
      if (want > reader.bufferSize()) {
        want = static_cast<uint32_t>(reader.bufferSize());
      }

      auto at = geometry_.blockOf(cluster) + done / perBlock;
      auto read = co_await reader.read(at, want / perBlock);
      if (!read) {
        co_return false;
      }

      if (!scanner.scan(read.data(), want, records)) {
        ended = true;
        break;
      }

      done += want;
    }
  }

  // The label a record of the root carried, which is what a rename rewrites and so beats the boot
  // block's copy. Only the root may hold one, so only listing the root can find it.
  if ((directory == root()) && !scanner.label().empty()) {
    label_ = scanner.label();
  }

  into.reserve(records.size());
  for (auto &record : records) {
    // Designated, because a positional initialiser silently puts a value into whichever field
    // happens to be next when Entry grows one -- which is the mistake archive.cpp records having
    // made.
    into.push_back(Entry{
        .name = std::move(record.name),
        .inode = record.cluster,
        .size = record.size,
        .kind = record.directory ? Kind::kDirectory : Kind::kFile,
        .modified = record.modified,
        .readOnly = record.readOnly,
    });
  }

  co_return true;
}

base::Async<Extent> FatFormat::extent(Reader &reader, Inode file, uint64_t offset) {
  auto chain = co_await chainOf(reader, file);
  if (!chain) {
    co_return Extent{};
  }

  auto perCluster = geometry_.bytesPerCluster();
  auto index = static_cast<size_t>(offset / perCluster);
  if (index >= chain->size()) {
    co_return Extent{};
  }

  // A chain laid down in order is a run of consecutive clusters, and reporting the run rather than
  // one cluster is the difference between one read per cluster and one per run.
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

// Everything below this line changes the volume.

base::Async<FatFormat::Located> FatFormat::locate(Reader &reader, Inode directory,
                                                  const std::string &name) {
  Located found;

  std::vector<Entry> listed;
  std::vector<fat::Entry> records;
  auto chain = co_await chainOf(reader, directory);
  if (!chain || chain->empty()) {
    co_return found;
  }

  auto perCluster = geometry_.bytesPerCluster();
  auto perBlock = geometry_.bytesPerBlock;
  fat::Scanner scanner;
  auto ended = false;

  for (auto cluster : *chain) {
    if (ended) {
      break;
    }

    for (uint32_t done = 0; done < perCluster;) {
      auto want = perCluster - done;
      if (want > reader.bufferSize()) {
        want = static_cast<uint32_t>(reader.bufferSize());
      }

      auto at = geometry_.blockOf(cluster) + done / perBlock;
      auto read = co_await reader.read(at, want / perBlock);
      if (!read) {
        co_return found;
      }

      if (!scanner.scan(read.data(), want, records)) {
        ended = true;
        break;
      }

      done += want;
    }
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

base::Async<bool> FatFormat::editRecords(Reader &reader, Chain chain, uint32_t first,
                                         uint32_t count,
                                         const std::function<void(uint8_t *, uint32_t)> &edit) {
  auto perBlock = geometry_.bytesPerBlock / fat::kRecordSize;
  auto perCluster = geometry_.recordsPerCluster();

  // A block at a time, because a run of records can cross one and reading each record on its own
  // would be a transfer per record of a name.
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

    for (uint32_t index = 0; index < here; ++index) {
      edit(held.data() + (offset + index) * fat::kRecordSize, done + index);
    }

    if (!co_await reader.write(block, 1, held)) {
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

  // The table itself, a block at a time, and not the FSInfo hint. The hint is documented in fat.h
  // as a cache and not an authority -- what is really free is what the table says -- so a volume
  // something else left with a stale hint would otherwise have this reporting that staleness.
  std::vector<uint8_t> table(geometry_.bytesPerBlock);
  uint64_t free = 0;
  uint64_t cached = 0;
  auto anyCached = false;

  for (uint32_t cluster = fat::kFirstCluster; cluster < fat::kFirstCluster + geometry_.clusterCount;
       ++cluster) {
    uint64_t block = 0;
    uint32_t offset = 0;
    fat::fatEntry(geometry_, cluster, block, offset);

    if (!anyCached || (block != cached)) {
      auto held = co_await reader.read(block, 1);
      if (!held) {
        co_return false;
      }

      memcpy(table.data(), held.data(), table.size());
      cached = block;
      anyCached = true;
    }

    if (fat::readEntry(table.data(), offset) == fat::kFreeCluster) {
      ++free;
    }
  }

  // Worth saying when the volume disagreed with itself, because it is free information about a
  // volume something else left dirty and nothing else here would ever look.
  if (hints_.freeCount && (hints_.freeCount != fat::kUnknownHint) && (hints_.freeCount != free)) {
    base::logWarning("The volume's free-cluster hint says %llu and the table says %llu.",
                     static_cast<unsigned long long>(hints_.freeCount),
                     static_cast<unsigned long long>(free));
  }

  freeClusters_ = free;
  countedFree_ = true;
  co_return true;
}

base::Async<bool> FatFormat::space(Reader &reader, Space &into) {
  if (!co_await countFree(reader)) {
    co_return false;
  }

  // The format's block is the cluster, not the device's sector: a caller multiplying blocks by
  // block size has to get bytes, and a volume with eight sectors to a cluster would be off by that
  // factor if this reported sectors.
  into.blockSize = geometry_.bytesPerCluster();
  into.totalBlocks = geometry_.clusterCount;
  into.freeBlocks = freeClusters_;

  // FAT counts nothing. There is no table of files to have a length -- a directory is a chain of
  // records like any other file -- so counting them would mean walking the whole tree.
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

  // Every copy of the table, because a volume carries more than one so that a torn write can be
  // recovered from -- which is only true if a write reaches all of them.
  for (uint32_t copy = 0; copy < geometry_.fatCount; ++copy) {
    if (!co_await reader.write(geometry_.mirrorOf(block, copy), 1, held)) {
      co_return false;
    }
  }

  co_return true;
}

base::Async<uint32_t> FatFormat::takeCluster(Reader &reader) {
  if (!hintsRead_ && geometry_.fsInfoBlock) {
    auto held = co_await reader.read(geometry_.fsInfoBlock, 1);
    if (held) {
      fat::readFreeHints(held.data(), geometry_.bytesPerBlock, hints_);
    }

    hintsRead_ = true;
  }

  auto perBlock = geometry_.entriesPerBlock();
  auto limit = fat::kFirstCluster + geometry_.clusterCount;

  // From wherever the volume last said it had room, wrapping once. The hint is a place to start and
  // not an authority: what is really free is what the table says, which is what this reads.
  auto start = hints_.nextFree;
  if ((start < fat::kFirstCluster) || (start >= limit)) {
    start = fat::kFirstCluster;
  }

  uint64_t cached = 0;
  auto anyCached = false;
  std::vector<uint8_t> table(geometry_.bytesPerBlock);

  for (uint32_t looked = 0; looked < geometry_.clusterCount; ++looked) {
    auto cluster = start + looked;
    if (cluster >= limit) {
      cluster -= geometry_.clusterCount;
    }

    uint64_t block = 0;
    uint32_t offset = 0;
    fat::fatEntry(geometry_, cluster, block, offset);

    if (!anyCached || (block != cached)) {
      auto held = co_await reader.read(block, 1);
      if (!held) {
        co_return 0;
      }

      memcpy(table.data(), held.data(), table.size());
      cached = block;
      anyCached = true;
    }

    if (fat::readEntry(table.data(), offset) != fat::kFreeCluster) {
      continue;
    }

    // Marked as the end of a chain before anything is told about it, so that a crash between here
    // and the link that follows leaves a cluster nothing points at rather than one two files do.
    if (!co_await setEntry(reader, cluster, fat::kEndOfChain)) {
      co_return 0;
    }

    // And emptied before anything can read it. What is in it is whatever was written there before,
    // which is somebody's deleted file -- so handing it over unwritten would be handing that over.
    // It is also what makes the part of a file past what has been written read as zeroes.
    if (!co_await reader.zero(geometry_.blockOf(cluster), geometry_.blocksPerCluster)) {
      (void)co_await setEntry(reader, cluster, fat::kFreeCluster);
      co_return 0;
    }

    hints_.nextFree = (cluster + 1 < limit) ? cluster + 1 : fat::kFirstCluster;
    // Kept up with the hint, but only once something has counted: before that there is no number
    // to decrement, and the scan when it comes will read the table as it is by then.
    if (countedFree_ && freeClusters_) {
      --freeClusters_;
    }

    if (hints_.freeCount && (hints_.freeCount != fat::kUnknownHint)) {
      --hints_.freeCount;
    }

    hintsDirty_ = true;
    (void)perBlock;
    co_return cluster;
  }

  desktop::base::logWarning("A volume has no free clusters left.");
  co_return 0;
}

base::Async<bool> FatFormat::freeChain(Reader &reader, uint32_t from) {
  std::vector<uint8_t> table(geometry_.bytesPerBlock);
  uint64_t cached = 0;
  auto anyCached = false;

  for (auto cluster = from; geometry_.holds(cluster);) {
    uint64_t block = 0;
    uint32_t offset = 0;
    fat::fatEntry(geometry_, cluster, block, offset);

    if (!anyCached || (block != cached)) {
      auto held = co_await reader.read(block, 1);
      if (!held) {
        co_return false;
      }

      memcpy(table.data(), held.data(), table.size());
      cached = block;
      anyCached = true;
    }

    auto next = fat::readEntry(table.data(), offset);
    if (!co_await setEntry(reader, cluster, fat::kFreeCluster)) {
      co_return false;
    }

    // The block just cached is one this has now changed, so what it holds is out of date.
    anyCached = false;

    if (countedFree_) {
      ++freeClusters_;
    }

    if (hints_.freeCount != fat::kUnknownHint) {
      ++hints_.freeCount;
    }

    hints_.nextFree = cluster;
    hintsDirty_ = true;

    if ((next >= fat::kEndOfChain) || (next == fat::kBadCluster) || (next == cluster)) {
      break;
    }

    cluster = next;
  }

  co_return true;
}

base::Async<bool> FatFormat::extendChain(Reader &reader, uint32_t &first, size_t clusters) {
  auto last = first;
  size_t held = 0;

  if (first) {
    auto chain = co_await chainOf(reader, first);
    if (!chain) {
      co_return false;
    }

    held = chain->size();
    last = chain->empty() ? 0 : chain->back();
  }

  while (held < clusters) {
    auto taken = co_await takeCluster(reader);
    if (!taken) {
      co_return false;
    }

    if (last) {
      if (!co_await setEntry(reader, last, taken)) {
        co_return false;
      }
    } else {
      first = taken;
    }

    last = taken;
    ++held;
  }

  co_return true;
}

base::Async<bool> FatFormat::makeDotRecords(Reader &reader, uint32_t cluster, Inode parent,
                                            uint64_t modified) {
  auto scratch = co_await reader.read(geometry_.blockOf(cluster), 1);
  if (!scratch) {
    co_return false;
  }

  // Zeroed first, because everything past the two records below is what says the directory ends
  // there and the cluster arrived holding whatever was in it before.
  memset(scratch.data(), 0, geometry_.bytesPerBlock);

  fat::Name self;
  fat::Name up;
  memset(self.shortName, ' ', sizeof(self.shortName));
  memset(up.shortName, ' ', sizeof(up.shortName));
  self.shortName[0] = '.';
  up.shortName[0] = '.';
  up.shortName[1] = '.';

  // The root has no cluster number here. It is written as zero, which is the convention every
  // reader of this format expects rather than the root's actual first cluster.
  auto above = (parent == root()) ? fat::kFreeCluster : static_cast<uint32_t>(parent);

  if (!fat::writeRecords(scratch.data(), geometry_.bytesPerBlock, self, cluster, 0, true,
                         modified) ||
      !fat::writeRecords(scratch.data() + fat::kRecordSize,
                         geometry_.bytesPerBlock - fat::kRecordSize, up, above, 0, true,
                         modified)) {
    co_return false;
  }

  for (uint32_t block = 0; block < geometry_.blocksPerCluster; ++block) {
    if (!co_await reader.write(geometry_.blockOf(cluster) + block, 1, scratch)) {
      co_return false;
    }

    // Only the first block carries the two records; the rest of the cluster is the zeroes this
    // buffer now holds beyond them.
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

  auto held = co_await reader.read(geometry_.fsInfoBlock, 1);
  if (held && fat::writeFreeHints(held.data(), geometry_.bytesPerBlock, hints_)) {
    // Not checked. A hint that did not reach the volume costs a search that starts in the wrong
    // place next time, which is not a reason to fail the write it belonged to.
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

  // A run of free records, which a deleted name leaves behind and the end of the directory is made
  // of. The run has to be contiguous: a name's records are read as one.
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

    // Everything from the end-of-directory marker on is free, so a directory with room past its
    // last name needs nothing allocated.
    if (fat::recordEndsDirectory(record)) {
      if (total - index >= count) {
        first = index;
        co_return true;
      }

      run = 0;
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

  // Nowhere it fits, so the directory grows by a cluster and the run goes at the front of it. A
  // directory's own length is its chain, so nothing has to be told it got longer.
  auto growing = static_cast<uint32_t>(directory);
  auto wanted = chain->size() + 1;
  if (!co_await extendChain(reader, growing, wanted)) {
    co_return false;
  }

  forgetChain(directory);
  auto grown = co_await chainOf(reader, directory);
  if (!grown || (grown->size() < wanted)) {
    co_return false;
  }

  // Zeroed, because what a directory holds past its last name is end-of-directory markers and the
  // cluster arrived holding whatever was in it before.
  auto added = grown->back();
  auto blocks = geometry_.blocksPerCluster;
  auto scratch = co_await reader.read(geometry_.blockOf(added), 1);
  if (!scratch) {
    co_return false;
  }

  memset(scratch.data(), 0, geometry_.bytesPerBlock);
  for (uint32_t block = 0; block < blocks; ++block) {
    if (!co_await reader.write(geometry_.blockOf(added) + block, 1, scratch)) {
      co_return false;
    }
  }

  first = static_cast<uint32_t>(grown->size() - 1) * perCluster;
  co_return true;
}

base::Async<bool> FatFormat::allocate(Reader &reader, Inode directory, const std::string &name,
                                      uint64_t offset, uint64_t length, uint64_t modified,
                                      Entry &into) {
  if (reader.readOnly()) {
    co_return false;
  }

  auto found = co_await locate(reader, directory, name);
  if (!found.found || found.entry.directory || found.entry.readOnly) {
    co_return false;
  }

  auto end = offset + length;
  if (end < offset) {
    co_return false;
  }

  // **This does not make the file longer.** A request covers whole pages, because that is what the
  // cache is made of, and the last page of a file runs past its last byte -- so a length taken from
  // one would be a file that grew to a page boundary because something wrote to it. What a file's
  // length is, is what setSize was told; this only finds room for the bytes that are inside it.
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

  // A file that had no clusters has one now, so what it is called has changed: FAT names a file by
  // its first cluster and this file did not have one. The record has to say so before anything else
  // can find it.
  forgetChain(found.entry.cluster);
  forgetChain(first);

  auto chain = co_await chainOf(reader, first);
  if (!chain || (chain->size() < wanted)) {
    co_return false;
  }

  auto updated = [&](uint8_t *record, uint32_t) {
    fat::updateRecord(record, first, size, modified);
  };

  auto records = co_await chainOf(reader, directory);
  if (!co_await editRecords(reader, records, found.entry.first + found.entry.records - 1, 1,
                            updated)) {
    co_return false;
  }

  (void)co_await saveHints(reader);

  into = Entry{.name = name,
               .inode = first,
               .size = size,
               .kind = Kind::kFile,
               .modified = modified,
               .readOnly = found.entry.readOnly};
  co_return true;
}

base::Async<bool> FatFormat::truncate(Reader &reader, Inode directory, const std::string &name,
                                      uint64_t size, uint64_t modified, Entry &into) {
  if (reader.readOnly() || (size > 0xffffffff)) {
    co_return false;
  }

  auto found = co_await locate(reader, directory, name);
  if (!found.found || found.entry.directory || found.entry.readOnly) {
    co_return false;
  }

  auto perCluster = geometry_.bytesPerCluster();
  auto wanted = static_cast<size_t>((size + perCluster - 1) / perCluster);
  auto first = found.entry.cluster;

  auto chain = co_await chainOf(reader, first);
  if (!chain) {
    co_return false;
  }

  if (chain->size() < wanted) {
    // The slack at the end of what the file already had, which is about to become part of it.
    //
    // A cluster is emptied when it is handed out, so everything the file grows into is zeroes --
    // but the cluster its old length ended in was handed out long ago and holds what was written to
    // it then. Bytes a file grew into read as zeroes, so this is where the last of them are made
    // so.
    auto tail = found.entry.size % perCluster;
    if (tail && !chain->empty()) {
      auto blockSize = geometry_.bytesPerBlock;
      auto last = (*chain)[chain->size() - 1];
      auto within = static_cast<uint32_t>(tail % blockSize);
      auto block = static_cast<uint32_t>(tail / blockSize);

      // The block the length falls inside is read, cleared from that byte on, and written back; the
      // whole blocks after it in the same cluster are simply cleared.
      if (within) {
        auto held = co_await reader.read(geometry_.blockOf(last) + block, 1);
        if (!held) {
          co_return false;
        }

        memset(held.data() + within, 0, blockSize - within);
        if (!co_await reader.write(geometry_.blockOf(last) + block, 1, held)) {
          co_return false;
        }

        ++block;
      }

      if ((block < geometry_.blocksPerCluster) &&
          !co_await reader.zero(geometry_.blockOf(last) + block,
                                geometry_.blocksPerCluster - block)) {
        co_return false;
      }
    }

    if (!co_await extendChain(reader, first, wanted)) {
      co_return false;
    }
  } else if (chain->size() > wanted) {
    // The clusters past the new length go back, and the one before them becomes the end of the
    // chain. A file cut to nothing loses its first cluster too, which is what makes it a file with
    // none rather than one with an empty one.
    auto from = (*chain)[wanted];
    if (wanted) {
      if (!co_await setEntry(reader, (*chain)[wanted - 1], fat::kEndOfChain)) {
        co_return false;
      }
    } else {
      first = fat::kFreeCluster;
    }

    if (!co_await freeChain(reader, from)) {
      co_return false;
    }
  }

  forgetChain(found.entry.cluster);
  forgetChain(first);

  auto updated = [&](uint8_t *record, uint32_t) {
    fat::updateRecord(record, first, size, modified);
  };

  auto records = co_await chainOf(reader, directory);
  if (!co_await editRecords(reader, records, found.entry.first + found.entry.records - 1, 1,
                            updated)) {
    co_return false;
  }

  (void)co_await saveHints(reader);

  into = Entry{.name = name,
               .inode = first,
               .size = size,
               .kind = Kind::kFile,
               .modified = modified,
               .readOnly = found.entry.readOnly};
  co_return true;
}

base::Async<bool> FatFormat::setModified(Reader &reader, Inode directory, const std::string &name,
                                         uint64_t modified, Entry &into) {
  if (reader.readOnly()) {
    co_return false;
  }

  auto found = co_await locate(reader, directory, name);
  if (!found.found || found.entry.readOnly) {
    co_return false;
  }

  auto update = [&](uint8_t *record, uint32_t) {
    fat::updateRecord(record, found.entry.cluster, found.entry.size, modified);
  };

  auto records = co_await chainOf(reader, directory);
  if (!records || !co_await editRecords(reader, records,
                                        found.entry.first + found.entry.records - 1, 1, update)) {
    co_return false;
  }

  // Decode what was stored rather than echoing the request: FAT records two-second precision and
  // callers should observe that native value immediately, not only after the next mount.
  std::vector<Entry> refreshed;
  if (!co_await list(reader, directory, refreshed)) {
    co_return false;
  }
  for (auto &entry : refreshed) {
    if (filesystem::sameName(entry.name, name)) {
      into = std::move(entry);
      co_return true;
    }
  }

  co_return false;
}

base::Async<bool> FatFormat::nameFor(Reader &reader, Inode directory, const std::string &name,
                                     fat::Name &into) {
  // The first form tried is the name itself, which works when it is already eight-and-three -- and
  // is what keeps a volume written here readable by something that knows nothing about long names.
  std::vector<Entry> listed;
  if (!co_await list(reader, directory, listed)) {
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

base::Async<bool> FatFormat::rename(Reader &reader, Inode directory, const std::string &name,
                                    const std::string &to, Entry &into) {
  if (reader.readOnly()) {
    co_return false;
  }

  auto found = co_await locate(reader, directory, name);
  if (!found.found) {
    co_return false;
  }

  auto existing = co_await locate(reader, directory, to);
  if (existing.found) {
    co_return false;
  }

  fat::Name encoded;
  if (!co_await nameFor(reader, directory, to, encoded)) {
    co_return false;
  }

  // The new records first and the old ones second. That order is what a crash between them leaves
  // behind: two names for one thing, which is a directory somebody can still read, rather than
  // none, which is a file nothing can reach.
  uint32_t first = 0;
  if (!co_await makeRoom(reader, directory, encoded.records, first)) {
    co_return false;
  }

  std::vector<uint8_t> run(encoded.records * fat::kRecordSize);
  if (!fat::writeRecords(run.data(), run.size(), encoded, found.entry.cluster, found.entry.size,
                         found.entry.directory, found.entry.modified)) {
    co_return false;
  }

  auto place = [&](uint8_t *record, uint32_t index) {
    memcpy(record, run.data() + index * fat::kRecordSize, fat::kRecordSize);
  };

  auto records = co_await chainOf(reader, directory);
  if (!records || !co_await editRecords(reader, records, first, encoded.records, place)) {
    co_return false;
  }

  auto erase = [](uint8_t *record, uint32_t) { fat::deleteRecords(record, fat::kRecordSize, 1); };
  if (!co_await editRecords(reader, records, found.entry.first, found.entry.records, erase)) {
    co_return false;
  }

  into = Entry{.name = to,
               .inode = found.entry.cluster,
               .size = found.entry.size,
               .kind = found.entry.directory ? Kind::kDirectory : Kind::kFile,
               .modified = found.entry.modified,
               .readOnly = found.entry.readOnly};
  co_return true;
}

base::Async<bool> FatFormat::create(Reader &reader, Inode directory, const std::string &name,
                                    bool isDirectory, uint64_t modified, Entry &into) {
  if (reader.readOnly()) {
    co_return false;
  }

  auto existing = co_await locate(reader, directory, name);
  if (existing.found) {
    co_return false;
  }

  fat::Name encoded;
  if (!co_await nameFor(reader, directory, name, encoded)) {
    co_return false;
  }

  // A directory needs a cluster from the start, because what it holds is its chain and an empty
  // chain is a directory that cannot be read. A file gets none until something writes to it.
  uint32_t cluster = fat::kFreeCluster;
  if (isDirectory) {
    cluster = co_await takeCluster(reader);
    if (!cluster) {
      co_return false;
    }
  }

  uint32_t first = 0;
  if (!co_await makeRoom(reader, directory, encoded.records, first)) {
    if (cluster) {
      (void)co_await freeChain(reader, cluster);
    }

    co_return false;
  }

  std::vector<uint8_t> run(encoded.records * fat::kRecordSize);
  if (!fat::writeRecords(run.data(), run.size(), encoded, cluster, 0, isDirectory, modified)) {
    co_return false;
  }

  auto place = [&](uint8_t *record, uint32_t index) {
    memcpy(record, run.data() + index * fat::kRecordSize, fat::kRecordSize);
  };

  auto chain = co_await chainOf(reader, directory);
  if (!chain || !co_await editRecords(reader, chain, first, encoded.records, place)) {
    co_return false;
  }

  if (isDirectory && !co_await makeDotRecords(reader, cluster, directory, modified)) {
    co_return false;
  }

  (void)co_await saveHints(reader);

  into = Entry{.name = name,
               .inode = cluster,
               .size = 0,
               .kind = isDirectory ? Kind::kDirectory : Kind::kFile,
               .modified = modified,
               .readOnly = false};
  co_return true;
}

base::Async<bool> FatFormat::remove(Reader &reader, Inode directory, const std::string &name) {
  if (reader.readOnly()) {
    co_return false;
  }

  auto found = co_await locate(reader, directory, name);
  if (!found.found || found.entry.readOnly) {
    co_return false;
  }

  // A directory that still holds something is refused rather than emptied. What it holds is
  // somebody else's to take out, and taking it out from here would leave whoever holds a handle to
  // one of those files looking at clusters that had been given away.
  if (found.entry.directory) {
    std::vector<Entry> held;
    if (!co_await list(reader, found.entry.cluster, held)) {
      co_return false;
    }

    if (!held.empty()) {
      co_return false;
    }
  }

  auto erase = [](uint8_t *record, uint32_t) { fat::deleteRecords(record, fat::kRecordSize, 1); };

  auto chain = co_await chainOf(reader, directory);
  if (!chain ||
      !co_await editRecords(reader, chain, found.entry.first, found.entry.records, erase)) {
    co_return false;
  }

  if (found.entry.cluster) {
    if (!co_await freeChain(reader, found.entry.cluster)) {
      co_return false;
    }

    forgetChain(found.entry.cluster);
  }

  (void)co_await saveHints(reader);
  co_return true;
}

} // namespace desktop::filesystem
