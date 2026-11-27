/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A volume in memory on the build machine
 *   Desktop File System Library
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <stddef.h>
#include <stdint.h>
#include <vector>

namespace desktop::filesystem {

// A block device held in this process's memory, for format code built for the build machine. A
// Reader constructed with handle() reads and writes it (memoryreader.cpp replaces reader.cpp
// there), and the device can keep every write, flush and discard that Reader sends, in order, for a
// test to replay some of them over an earlier copy of the contents:
// services/desktopfs/crashpoints.cpp does, to find what a volume holds wherever it stops.
//
// Transfers take effect at once and never suspend, so a format's awaits on its Reader all finish
// before they return: a caller that is not a coroutine can take their results with wait(). A
// device without a volatile cache answers flush() at once too; recording it is what lets a test
// reorder the writes between two flushes.
class MemoryDevice {
public:
  enum class Kind : uint8_t {
    kWrite,
    kFlush,

    // Blocks that hold nothing the format will read again, which a device may make read as
    // anything until they are written. The device here keeps what they held.
    kDiscard,
  };

  // One request, as the Reader sent it: for a write, `bytes` holds what was written.
  struct Event {
    Kind kind = Kind::kWrite;
    uint64_t block = 0;
    uint64_t count = 0;
    std::vector<uint8_t> bytes;
  };

  MemoryDevice(uint32_t blockSize, std::vector<uint8_t> contents);
  ~MemoryDevice();

  MemoryDevice(const MemoryDevice &) = delete;
  MemoryDevice &operator=(const MemoryDevice &) = delete;

  // What a Reader is constructed with to reach this device. It names nothing in the kernel.
  ChannelHandle handle() const { return ChannelHandle(id_); }

  uint32_t blockSize() const { return blockSize_; }
  uint64_t blockCount() const { return contents_.size() / blockSize_; }

  std::vector<uint8_t> &contents() { return contents_; }

  // Whether requests are kept in events(), from now on.
  void record(bool recording) { recording_ = recording; }
  std::vector<Event> &events() { return events_; }

  // The device a handle() names, or null. For memoryreader.cpp.
  static MemoryDevice *named(ChannelHandle handle);

  // The device's side of the Reader's requests, which memoryreader.cpp makes. False if the blocks
  // are not all within it.
  bool read(uint64_t block, uint64_t count, uint8_t *into) const;
  bool write(uint64_t block, uint64_t count, const uint8_t *from);
  bool flush();
  bool discard(uint64_t block, uint64_t count);

private:
  bool within(uint64_t block, uint64_t count) const;

  uint64_t id_ = 0;
  uint32_t blockSize_;
  std::vector<uint8_t> contents_;
  bool recording_ = false;
  std::vector<Event> events_;
};
} // namespace desktop::filesystem
