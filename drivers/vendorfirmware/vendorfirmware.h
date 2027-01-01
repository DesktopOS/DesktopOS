/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Firmware that may not be distributed
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "archive.h"

#include <base/async.h>
#include <base/executor.h>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::drivers {
// Apple's firmware for the devices of an Apple silicon Mac, which may not be distributed. The Asahi
// installer, which puts m1n1 on a Mac, copies it from macOS to the boot partition, as a tar archive
// of files named as Linux names them. See firmware/README.md.
class VendorFirmware {
public:
  // Finds the archive on a boot partition, which may not be mounted yet, and waits a while for one
  // that has it. False, having said why, if there is none. `name` is the device's, for the log.
  base::Async<bool> open(base::Executor &executor, std::string name);

  // The contents of a file, read from the boot partition each time. Nothing if there is none of
  // that name, or it cannot be read.
  std::optional<std::vector<uint8_t>> read(std::string_view name) const;

private:
  bool index(const std::string &path);

  std::string path_;
  Archive files_;
};
} // namespace desktop::drivers
