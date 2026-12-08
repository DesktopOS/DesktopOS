/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The running build
 *   Desktop Setup Library
 **********************************************************/
#include "build.h"
#include "digest.h"

#include <cstring>
#include <sys/utsname.h>

namespace desktop::setup {

base::Async<bool> RunningBuild::identify() {
  auto &report = services_.report();
  if (!survey_.system || survey_.system->seal.empty()) {
    co_return report.fail("/Desktop is not a sealed system volume, so there is nothing to install");
  }
  seal_ = survey_.system->seal;

  struct utsname running = {};
  if (uname(&running) == 0) {
    version_ = running.release;
  }

  auto space = services_.vfs().spaceRequest();
  space.setTarget("/Desktop");
  auto room = co_await space.send();
  if (!room.ok()) {
    co_return report.fail("sizing the system volume failed (%ld)",
                          static_cast<long>(room.status()));
  }
  systemBytes_ = room.results().getTotalBlocks() * room.results().getBlockSize();

  for (const auto &mount : survey_.mounts) {
    if (!isFat(mount)) {
      continue;
    }
    auto directory = mount.target + "/" + kRemovableDirectory;
    if (archiveSeal(directory + "/" + kBootFiles[kArchive]) == seal_) {
      directory_ = directory;
      break;
    }
  }
  co_return true;
}

base::Async<bool> RunningBuild::load() {
  auto &report = services_.report();
  if (directory_.empty()) {
    co_return report.fail(Problem::kNoBootFiles,
                          "no FAT volume holds %s/%s naming the running system volume, so there "
                          "are no boot files to install",
                          kRemovableDirectory, kBootFiles[kArchive]);
  }

  files_.resize(kBootFileCount);
  for (size_t index = 0; index < kBootFileCount; ++index) {
    auto path = directory_ + "/" + kBootFiles[index];
    if (!readWhole(path, files_[index]) || files_[index].empty()) {
      co_return report.fail("reading %s failed", path.c_str());
    }
    digests_[index] = sha256(files_[index]);
  }
  co_return true;
}

base::Async<bool> RunningBuild::read(uint64_t offset, uint64_t size, uint8_t *into) {
  auto &report = services_.report();
  if (!disk_) {
    const Partition *source = nullptr;
    for (const auto &partition : survey_.partitions) {
      if (partition.name == survey_.system->source) {
        source = &partition;
      }
    }
    if (!source) {
      co_return report.fail("the partition layer does not list %s", survey_.system->source.c_str());
    }

    auto request = services_.volumes().openRequest();
    request.setName(source->name.c_str());
    auto opened = co_await request.send();
    if (!opened.ok()) {
      co_return report.fail("opening %s failed (%ld)", source->name.c_str(),
                            static_cast<long>(opened.status()));
    }
    disk_ = std::make_unique<Blocks>(services_, opened.handles.volume.take(), source->blockSize);
    buffer_ = co_await borrow(*disk_, kReadSize);
  }

  if (!buffer_ || !co_await transfer(*disk_, false, offset, size, *buffer_)) {
    co_return false;
  }
  memcpy(into, buffer_->bytes, size);
  co_return true;
}
} // namespace desktop::setup
