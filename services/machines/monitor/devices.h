/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The guest's console, entropy and system image
 *   Desktop Machines Service
 **********************************************************/
#pragma once
#include "virtio.h"
#include <string>

namespace desktop::machines::monitor::virtio {

// Linux's console, hvc0: what it writes goes to the log a line at a time, and nothing is read.
class Console : public Device {
public:
  Console(Memory &memory, std::function<void()> raise);

protected:
  void notified(unsigned queue) override;

private:
  void add(const uint8_t *bytes, size_t size);

  std::string line_;
};

// Random bytes, from the host's.
class Entropy : public Device {
public:
  Entropy(Memory &memory, std::function<void()> raise);

protected:
  void notified(unsigned queue) override;
};

// The system image, mapped read-only at `address`, which Linux reads in place. A flush has nothing
// to do.
class PersistentMemory : public Device {
public:
  PersistentMemory(Memory &memory, std::function<void()> raise, uint64_t address, uint64_t size);

protected:
  void notified(unsigned queue) override;
  uint32_t configuration(uint64_t offset, unsigned size) override;

private:
  uint64_t region_[2];
};
} // namespace desktop::machines::monitor::virtio
