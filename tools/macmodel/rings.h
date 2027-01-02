/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: the rings of a coprocessor's services
 *   Desktop Tools
 **********************************************************/
#pragma once
#include <stdint.h>

// An endpoint of a coprocessor's that has services, whose entries go through a ring for either side
// in memory the driver gives it. Each device that has one takes its lock around every call.
namespace desktop::macmodel {
class Rings {
public:
  // The longest entry, without what the ring needs of it.
  static constexpr uint32_t kLongest = 1024;

  struct Entry {
    uint32_t channel;
    uint32_t kind;
    uint32_t length;
    uint8_t bytes[kLongest];
  };

  struct Host {
    // Copies to or from memory the coprocessor reaches, and sends a message from an endpoint.
    void (*reach)(uint64_t address, void *own, uint64_t size, bool write);
    void (*say)(uint32_t endpoint, uint64_t message);

    // The driver has the rings, and then puts an entry.
    void (*begin)(Rings &rings);
    void (*take)(Rings &rings, const Entry &entry);
  };

  // `magic` is what each of its own entries begins with.
  constexpr Rings(uint32_t endpoint, uint32_t magic, const Host &host)
      : endpoint_(endpoint), magic_(magic), host_(host) {}

  uint32_t endpoint() const { return endpoint_; }

  void hear(uint64_t message);

  // Puts an entry, in two parts.
  void put(uint32_t channel, uint32_t kind, const void *header, uint32_t headerLength,
           const void *payload, uint32_t length);

private:
  uint32_t word(uint32_t ring, uint32_t at) const;
  void setWord(uint32_t ring, uint32_t at, uint32_t value) const;
  void hearEntries();

  uint32_t endpoint_;
  uint32_t magic_;
  const Host &host_;
  uint64_t memory_ = 0;
  bool running_ = false;
};
} // namespace desktop::macmodel
