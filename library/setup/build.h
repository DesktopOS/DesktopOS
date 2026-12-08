/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Builds to install
 *   Desktop Setup Library
 **********************************************************/
#pragma once
#include "bootfiles.h"
#include "disks.h"

#include <base/async.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace desktop::setup {

// A build that can be installed: where one comes from is what its kinds differ in, and an install
// is the same for all of them.
//
// identify() says which build it is, then load() gets its files, then read() gives its system
// volume, which whoever installs it copies a part at a time.
class Build {
public:
  virtual ~Build() = default;

  // Finds out which build this is, so it can be compared with what is installed before much is read
  // or fetched.
  virtual base::Async<bool> identify() = 0;

  // Reads or fetches everything an install writes, and checks it.
  virtual base::Async<bool> load() = 0;

  // Reads `size` bytes at `offset` of the system volume, at most kReadSize.
  virtual base::Async<bool> read(uint64_t offset, uint64_t size, uint8_t *into) = 0;

  // The most read() gives at once. A multiple of every block size a disk reports.
  static constexpr size_t kReadSize = 1024 * 1024;

  // Where it comes from, as a person would name it.
  virtual std::string location() const = 0;

  // The source to record beside it, for an update to fetch from, or empty for a build that was not
  // fetched.
  virtual std::string source() const { return {}; }

  // Its system volume's seal, and the release it is, if it says.
  const std::string &seal() const { return seal_; }
  const std::string &version() const { return version_; }

  // Its system volume's size: zero for a fetched build until load().
  uint64_t systemBytes() const { return systemBytes_; }

  // The size of the boot files together, or zero if it is not known.
  uint64_t bootBytes() const { return bootBytes_; }

  // The three kBootFiles once load() has got them, and their digests, which a fetched build's
  // manifest gives before.
  const BootFileContents &files() const { return files_; }
  const BootFileDigests &digests() const { return digests_; }

protected:
  std::string seal_;
  std::string version_;
  uint64_t systemBytes_ = 0;
  uint64_t bootBytes_ = 0;
  BootFileContents files_;
  BootFileDigests digests_;
};

// The running build: the system volume /Desktop is mounted from, and boot files whose archive names
// it: those this boot's loader came from, or else any on a FAT volume.
class RunningBuild : public Build {
public:
  RunningBuild(Services &services, const Survey &survey) : services_(services), survey_(survey) {}

  base::Async<bool> identify() override;
  base::Async<bool> load() override;
  base::Async<bool> read(uint64_t offset, uint64_t size, uint8_t *into) override;
  std::string location() const override { return directory_; }

  // The directory holding its boot files, such as /Volumes/BOOT/EFI/BOOT, or empty if no volume
  // has them, when load() fails, and why, for a program to say before it tries.
  const std::string &directory() const { return directory_; }
  static const char *missing();

private:
  Services &services_;
  const Survey &survey_;
  std::string directory_;
  std::unique_ptr<Blocks> disk_;
  std::unique_ptr<Buffer> buffer_;
};

// What a source names its build and its files by. tools/netboot.py writes one, and
// tools/publish.py serves it.
inline constexpr const char *kManifest = "Install.txt";

// A build fetched from an http or https URL, or read from a directory, that holds a manifest. Every
// file is checked against the manifest, and nothing says who wrote that. See
// kernel/boot.md#installing-over-the-network.
//
// Fetching blocks the thread, so a program with a window does it on another.
class FetchedBuild : public Build {
public:
  // One file the manifest names.
  struct Listed {
    uint64_t size = 0;
    std::string digest;
    std::string path;
  };

  FetchedBuild(std::string source, Report &report) : source_(std::move(source)), report_(report) {}

  base::Async<bool> identify() override;
  base::Async<bool> load() override;
  base::Async<bool> read(uint64_t offset, uint64_t size, uint8_t *into) override;
  std::string location() const override { return source_; }
  std::string source() const override { return source_; }

private:
  std::string locate(const std::string &path) const;
  bool fetchListed(const Listed &listed, std::vector<uint8_t> &into);
  bool readImage();

  std::string source_;
  Report &report_;
  Listed boot_[kBootFileCount];
  Listed system_;

  // The system volume's RAM disk file without its trailer, which is a disk image with its trailing
  // zeros removed, and where in that image the system volume is.
  std::vector<uint8_t> image_;
  uint64_t volumeOffset_ = 0;
};
} // namespace desktop::setup
