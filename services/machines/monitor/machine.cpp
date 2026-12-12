/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A Linux guest
 *   Desktop Machines Service
 **********************************************************/
#include "machine.h"
#include "balloon.h"
#include "devices.h"
#include <algorithm>
#include <base/log.h>
#include <unistd.h>

namespace desktop::machines::monitor {

void Machine::stop(int status) { _exit(status); }

bool Machine::start() {
  auto error = memory_.create(configuration_.memory, configuration_.bytes);
  if (error != SystemCallError::kSuccess) {
    base::logError("Could not make Linux's memory (%d).", static_cast<int>(error));
    return false;
  }

  // The system image above the memory, at a gigabyte, where Linux can map it whole.
  constexpr uint64_t kGigabyte = uint64_t{1} << 30;
  imageAddress_ = (std::max(memory_.top(), kHighStart) + kGigabyte - 1) & ~(kGigabyte - 1);
  error = memory_.mapImage(configuration_.image, imageAddress_, configuration_.imageSize);
  if (error != SystemCallError::kSuccess) {
    base::logError("Could not map Linux's system image (%d).", static_cast<int>(error));
    return false;
  }

  early_ = base::logEnabled(base::LogLevel::kDebug);
  makeInterruptController();
  devices_.push_back(std::make_unique<virtio::Console>(memory_, line(0)));
  auto sockets = std::make_unique<virtio::Sockets>(memory_, line(1), lock_);
  sockets_ = sockets.get();
  devices_.push_back(std::move(sockets));
  devices_.push_back(std::make_unique<virtio::PersistentMemory>(memory_, line(2), imageAddress_,
                                                                configuration_.imageSize));
  devices_.push_back(std::make_unique<virtio::Entropy>(memory_, line(3)));
  auto balloon = std::make_unique<virtio::Balloon>(memory_, line(4));
  balloon_ = balloon.get();
  devices_.push_back(std::move(balloon));
  if ((error = sockets_->start()) != SystemCallError::kSuccess) {
    base::logError("Could not start Linux's sockets (%d).", static_cast<int>(error));
    return false;
  }

  if (!load() || !build()) {
    return false;
  }
  startFirst();
  return true;
}

uint64_t Machine::read(uint64_t address, unsigned size) {
  if ((address >= kDevicesStart) && (address - kDevicesStart < devices_.size() * kDeviceSize)) {
    auto &device = *devices_[(address - kDevicesStart) / kDeviceSize];
    return device.read(address & (kDeviceSize - 1), size);
  }
  return readOther(address, size);
}

void Machine::write(uint64_t address, unsigned size, uint64_t value) {
  if ((address >= kDevicesStart) && (address - kDevicesStart < devices_.size() * kDeviceSize)) {
    auto &device = *devices_[(address - kDevicesStart) / kDeviceSize];
    device.write(address & (kDeviceSize - 1), size, static_cast<uint32_t>(value));
    return;
  }
  writeOther(address, size, value);
}

void Machine::serial(uint8_t byte) {
  if (byte == '\n') {
    base::logDebug("Linux: %s", serialLine_.c_str());
    serialLine_.clear();
  } else if (byte != '\r') {
    serialLine_ += static_cast<char>(byte);
  }
}

void Machine::stopped() {
  if (running_.fetch_sub(1) == 1) {
    base::logInfo("Linux stopped.");
    stop(0);
  }
}
} // namespace desktop::machines::monitor
