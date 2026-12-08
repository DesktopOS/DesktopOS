/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A build fetched from a source
 *   Desktop Setup Library
 **********************************************************/
#include "build.h"
#include "digest.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <curl/curl.h>
#include <string_view>

namespace desktop::setup {
namespace {

// The role a manifest names each file by: the boot files', in kBootFiles' order, and the system
// volume's RAM disk file's.
constexpr const char *kBootRoles[kBootFileCount] = {"loader", "kernel", "archive"};
constexpr const char *kSystemRole = "system";

// The RAM disk file's trailer, as tools/mkramdisk.py writes it: this, then the image's full size.
constexpr char kRamDiskMagic[8] = {'D', 'T', 'O', 'P', 'R', 'A', 'M', 'D'};
constexpr size_t kRamDiskTrailer = 16;

// The superblock fields an install reads, at their offsets in block 0 of a desktopfs volume. See
// services/desktopfs/desktopfs.h and SUPERBLOCK in tools/desktopfs.py.
constexpr char kDesktopFsMagic[8] = {'D', 'T', 'O', 'P', 'F', 'S', '\0', '\0'};
constexpr size_t kSuperBlockSize = 12;
constexpr size_t kSuperBlockCount = 16;
constexpr size_t kSuperDigest = 144;
constexpr size_t kDigestSize = 32;

template <typename Integer> Integer readLittle(const std::vector<uint8_t> &bytes, size_t at) {
  Integer value = 0;
  for (size_t index = 0; index < sizeof(Integer); ++index) {
    value |= static_cast<Integer>(bytes[at + index]) << (8 * index);
  }
  return value;
}

struct Fetching {
  Report &report;
  std::string name;
};

int reportProgress(void *context, curl_off_t total, curl_off_t now, curl_off_t, curl_off_t) {
  auto &fetching = *static_cast<Fetching *>(context);
  if (total > 0) {
    fetching.report.progress(Stage::kFetching, fetching.name, static_cast<uint64_t>(now),
                             static_cast<uint64_t>(total));
  }
  return 0;
}

size_t collect(char *data, size_t size, size_t count, void *context) {
  auto &into = *static_cast<std::vector<uint8_t> *>(context);
  into.insert(into.end(), data, data + size * count);
  return size * count;
}

// Reads a whole file from a URL or a path. `expected`, when not zero, is the size the manifest
// gives, which only reserves room: what was fetched is checked against the manifest afterwards.
bool fetch(const std::string &location, uint64_t expected, std::vector<uint8_t> &into,
           Report &report) {
  into.clear();
  if (location.find("://") == std::string::npos) {
    if (!readWhole(location, into)) {
      return report.fail("reading %s failed: %s", location.c_str(), strerror(errno));
    }
    return true;
  }

  // Once for the process, however many threads fetch.
  static const bool started = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
  auto *curl = started ? curl_easy_init() : nullptr;
  if (!curl) {
    return report.fail("could not start libcurl");
  }
  into.reserve(expected);

  Fetching fetching{report, location.substr(location.find_last_of('/') + 1)};
  char problem[CURL_ERROR_SIZE] = {};
  curl_easy_setopt(curl, CURLOPT_URL, location.c_str());
  curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, problem);
  curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
  // Gives up on a transfer that stalls, rather than on one that is merely long.
  curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1024L);
  curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, collect);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &into);
  curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, reportProgress);
  curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &fetching);
  curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);

  auto result = curl_easy_perform(curl);
  curl_easy_cleanup(curl);
  if (result != CURLE_OK) {
    return report.fail("fetching %s failed: %s", location.c_str(),
                       problem[0] ? problem : curl_easy_strerror(result));
  }
  return true;
}
} // namespace

// A file the manifest names, relative to the directory the manifest is in.
std::string FetchedBuild::locate(const std::string &path) const {
  return source_ + (source_.ends_with("/") ? "" : "/") + path;
}

// Reads the manifest: the seal, the version if it names one, and every file by role.
base::Async<bool> FetchedBuild::identify() {
  std::vector<uint8_t> contents;
  auto location = locate(kManifest);
  if (!fetch(location, 0, contents, report_)) {
    co_return false;
  }

  bool found[kBootFileCount] = {};
  bool foundSystem = false;
  std::string text(contents.begin(), contents.end());
  size_t at = 0;
  while (at < text.size()) {
    auto end = text.find('\n', at);
    if (end == std::string::npos) {
      end = text.size();
    }
    std::string line = text.substr(at, end - at);
    at = end + 1;

    char role[16];
    char digest[65];
    char path[256];
    unsigned long long size = 0;
    if (line.empty() || line.starts_with("#")) {
      continue;
    }
    if (sscanf(line.c_str(), "seal %64s", digest) == 1) {
      seal_ = lower(digest);
      continue;
    }
    // Any other line of two words says something about the build. One this build does not know is
    // a later build's to read, so a manifest can say more without an installed system refusing it.
    char key[16];
    char value[65];
    char more[2];
    if (sscanf(line.c_str(), "%15s %64s %1s", key, value, more) == 2) {
      if (!strcmp(key, "version")) {
        version_ = value;
      }
      continue;
    }

    // Paths are relative to the manifest, so a manifest cannot reach outside its source.
    if ((sscanf(line.c_str(), "%15s %llu %64s %255s", role, &size, digest, path) != 4) ||
        (path[0] == '/') || strstr(path, "..") || strstr(path, "://")) {
      co_return report_.fail("%s has a line it does not understand: \"%s\"", location.c_str(),
                             line.c_str());
    }

    Listed listed{size, lower(digest), path};
    if (!strcmp(role, kSystemRole)) {
      system_ = listed;
      foundSystem = true;
    }
    for (size_t index = 0; index < kBootFileCount; ++index) {
      if (!strcmp(role, kBootRoles[index])) {
        boot_[index] = listed;
        bootBytes_ += size;
        digests_[index] = listed.digest;
        found[index] = true;
      }
    }
  }

  if (!foundSystem || (seal_.size() != kDigestSize * 2) ||
      !std::all_of(std::begin(found), std::end(found), [](bool has) { return has; })) {
    co_return report_.fail("%s does not name a seal, a system volume and the three boot files",
                           location.c_str());
  }
  co_return true;
}

// Fetches one file the manifest names, and checks it is what the manifest says.
bool FetchedBuild::fetchListed(const Listed &listed, std::vector<uint8_t> &into) {
  auto location = locate(listed.path);
  if (!fetch(location, listed.size, into, report_)) {
    return false;
  }
  if (into.size() != listed.size) {
    return report_.fail("%s is %zu bytes, and the manifest says %llu. If the build changed while "
                        "it was being fetched, try again",
                        location.c_str(), into.size(),
                        static_cast<unsigned long long>(listed.size));
  }
  if (sha256(into) != listed.digest) {
    return report_.fail("%s is not the file the manifest names: its SHA-256 differs. If the build "
                        "changed while it was being fetched, try again",
                        location.c_str());
  }
  return true;
}

// Finds the system volume in the fetched RAM disk file: a disk image whose first MBR partition is a
// desktopfs volume claiming the manifest's seal. The claim is checked here, and the file system
// verifies it against the volume's contents once the volume is written.
bool FetchedBuild::readImage() {
  if ((image_.size() < kRamDiskTrailer) || memcmp(image_.data() + image_.size() - kRamDiskTrailer,
                                                  kRamDiskMagic, sizeof(kRamDiskMagic))) {
    return report_.fail("the system volume's file is not a RAM disk file");
  }
  auto imageBytes = readLittle<uint64_t>(image_, image_.size() - 8);
  image_.resize(image_.size() - kRamDiskTrailer);

  if ((image_.size() < 512) || (image_.size() > imageBytes) || (image_[510] != 0x55) ||
      (image_[511] != 0xaa) || !image_[446 + 4]) {
    return report_.fail("the system volume's image has no master boot record");
  }
  volumeOffset_ = uint64_t{readLittle<uint32_t>(image_, 446 + 8)} * 512;
  auto partitionBytes = uint64_t{readLittle<uint32_t>(image_, 446 + 12)} * 512;

  // What the image holds at a byte offset, the removed zeros included.
  std::vector<uint8_t> superblock(kSuperDigest + kDigestSize);
  for (size_t index = 0; index < superblock.size(); ++index) {
    auto offset = volumeOffset_ + index;
    superblock[index] = offset < image_.size() ? image_[offset] : 0;
  }
  auto blockSize = readLittle<uint32_t>(superblock, kSuperBlockSize);
  auto volumeBytes = readLittle<uint64_t>(superblock, kSuperBlockCount) * blockSize;
  if (memcmp(superblock.data(), kDesktopFsMagic, sizeof(kDesktopFsMagic)) || !blockSize ||
      (blockSize % 512) || (volumeOffset_ + partitionBytes > imageBytes) || !volumeBytes ||
      (volumeBytes > partitionBytes)) {
    return report_.fail("the system volume's image does not hold a desktopfs volume");
  }

  auto claimed = hex(superblock.data() + kSuperDigest, kDigestSize);
  if (claimed != seal_) {
    return report_.fail("the system volume is sealed %s, and the manifest says %s", claimed.c_str(),
                        seal_.c_str());
  }
  systemBytes_ = volumeBytes;
  return true;
}

base::Async<bool> FetchedBuild::load() {
  files_.resize(kBootFileCount);
  for (size_t index = 0; index < kBootFileCount; ++index) {
    if (!fetchListed(boot_[index], files_[index])) {
      co_return false;
    }
  }
  if (archiveSeal(files_[kArchive]) != seal_) {
    co_return report_.fail("the boot archive does not name the manifest's seal");
  }
  if (!fetchListed(system_, image_) || !readImage()) {
    co_return false;
  }
  report_.done("fetched, and every file matches the manifest");
  co_return true;
}

base::Async<bool> FetchedBuild::read(uint64_t offset, uint64_t size, uint8_t *into) {
  // What the file holds, then the zeros it left out.
  auto from = volumeOffset_ + offset;
  auto held = from < image_.size() ? std::min<uint64_t>(size, image_.size() - from) : 0;
  if (held) {
    memcpy(into, image_.data() + from, held);
  }
  memset(into + held, 0, size - held);
  co_return true;
}
} // namespace desktop::setup
