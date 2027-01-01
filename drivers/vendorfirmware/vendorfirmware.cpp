/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Firmware that may not be distributed
 *   Desktop Drivers
 **********************************************************/
#include "vendorfirmware.h"

#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <chrono>
#include <cstdio>
#include <memory>
#include <span>
#include <vfs.rpc.h>

namespace desktop::drivers {
namespace {
// Where the boot partition has the archive, and how long to wait for the partition.
constexpr const char *kArchive = "vendorfw/firmware.tar";
constexpr auto kLook = std::chrono::milliseconds(250);
constexpr unsigned kLooks = 120;

using File = std::unique_ptr<FILE, int (*)(FILE *)>;

File openFile(const std::string &path) { return {std::fopen(path.c_str(), "rb"), std::fclose}; }

bool readAt(FILE *file, uint64_t offset, std::span<uint8_t> bytes) {
  return (std::fseek(file, static_cast<long>(offset), SEEK_SET) == 0) &&
         (std::fread(bytes.data(), 1, bytes.size(), file) == bytes.size());
}
} // namespace

bool VendorFirmware::index(const std::string &path) {
  auto file = openFile(path);
  if (!file) {
    return false;
  }
  std::fseek(file.get(), 0, SEEK_END);
  auto length = std::ftell(file.get());
  if (!files_.index(length > 0 ? static_cast<uint64_t>(length) : 0,
                    [&](uint64_t offset, std::span<uint8_t> bytes) {
                      return readAt(file.get(), offset, bytes);
                    })) {
    base::logError("%s is damaged.", path.c_str());
    return false;
  }
  path_ = path;
  return true;
}

base::Async<bool> VendorFirmware::open(base::Executor &executor, std::string name) {
  if (!path_.empty()) {
    co_return true;
  }
  auto opened = co_await base::openService(executor, "vfs");
  if (!opened.ok()) {
    base::logError("%s has no firmware: the volumes cannot be listed (%ld).", name.c_str(),
                   static_cast<long>(opened.status()));
    co_return false;
  }
  base::rpc::Client transport(executor, opened.handles.service.take(), rpc::Vfs::kInterfaceId);
  rpc::Vfs::Client vfs(transport);
  transport.start();

  auto timer = base::Timer::create();
  for (unsigned looks = 0; path_.empty() && (looks < kLooks); ++looks) {
    if (looks) {
      timer.setAfter(kLook);
      (void)co_await base::Awaitable(executor, timer.handle());
    }
    auto mounts = co_await vfs.mountsRequest().send();
    if (!mounts.ok()) {
      break;
    }
    for (auto mount : mounts.results().getMounts()) {
      if (mount.getBoot() && index(std::string(mount.getTarget().cStr()) + "/" + kArchive)) {
        break;
      }
    }
  }
  transport.stop();
  if (path_.empty()) {
    base::logError("%s has no firmware: no boot partition has %s.", name.c_str(), kArchive);
    co_return false;
  }
  base::logInfo("%s has its firmware from %s.", name.c_str(), path_.c_str());
  co_return true;
}

std::optional<std::vector<uint8_t>> VendorFirmware::read(std::string_view name) const {
  auto found = files_.find(name);
  if (!found) {
    return std::nullopt;
  }
  auto file = openFile(path_);
  std::vector<uint8_t> bytes(found->size);
  if (!file || !readAt(file.get(), found->offset, bytes)) {
    base::logError("Could not read %s from %s.", std::string(name).c_str(), path_.c_str());
    return std::nullopt;
  }
  return bytes;
}
} // namespace desktop::drivers
