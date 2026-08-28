/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   FAT32 as a file system format
 *   Desktop Core Program
 **********************************************************/
#include "fatformat.h"

#include <base/log.h>
#include <stdio.h>
#include <string.h>

namespace desktop::filesystem {
namespace {

// A chain longer than this is a volume whose file allocation table loops, which is the one way a
// corrupt table can be made to cost this process everything it has rather than one bad answer.
constexpr size_t kMaximumChain = 1u << 22;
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

base::Async<const std::vector<uint32_t> *> FatFormat::chainOf(Reader &reader, Inode file) {
  for (auto &known : chains_) {
    if (known.first == file) {
      co_return &known.second;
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

  chains_.emplace_back(file, std::move(chain));
  co_return &chains_.back().second;
}

base::Async<bool> FatFormat::list(Reader &reader, Inode directory, std::vector<Entry> &into) {
  const auto *chain = co_await chainOf(reader, directory);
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
    into.push_back(Entry{std::move(record.name), record.cluster, record.size, record.directory,
                         record.modified, record.readOnly});
  }

  co_return true;
}

base::Async<Extent> FatFormat::extent(Reader &reader, Inode file, uint64_t offset) {
  const auto *chain = co_await chainOf(reader, file);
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
} // namespace desktop::filesystem
