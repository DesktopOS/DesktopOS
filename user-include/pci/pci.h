/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   PCI function helpers
 *   Desktop PCI Library
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <desktop/export.h>

namespace desktop::pci {

// What one vector sends: the address the function writes and the data it writes there.
struct Message {
  uint64_t address;
  uint32_t data;
};

// The common setup every bus-mastering PCI driver needs and is easy to get subtly wrong: enabling
// memory and DMA, discovering MSI-X/MSI, identifying any BAR containing an MSI-X table, and
// programming its vectors. Firmware routes neither pins nor messages here; it only assigns the
// function's windows.
class Export Function {
public:
  // Without `table`, leaves out the function's MSI-X, for a device known to send only MSI.
  void probe(volatile void *configuration, bool table = true);

  uint32_t neededRegisters() const { return needed_; }

  // How many vectors programVectors accepts: the MSI-X table's entries, one for a function with
  // only MSI, and none for a function with neither.
  unsigned vectorCount() const;

  // Programs vector i to send messages[i] and enables messages, MSI-X when the function has it and
  // MSI otherwise. Table entries past `count` are left as they were, which after a reset is masked.
  // Fails if `count` is zero or more than vectorCount(); MSI is given one vector even when the
  // function offers several, since several MSI vectors share one address and need data values
  // aligned to their count.
  bool programVectors(volatile uint8_t *const *bars, const Message *messages, unsigned count,
                      const char *&reason);

  bool programOneVector(volatile uint8_t *const *bars, uint64_t address, uint32_t data,
                        const char *&reason) {
    Message message{address, data};
    return programVectors(bars, &message, 1, reason);
  }

  bool usesMsix() const { return selected_ == Selection::kMsix; }
  bool usesMsi() const { return selected_ == Selection::kMsi; }

  // What the function shows of its access to memory and of vector 0, for a driver whose device has
  // gone quiet: a function reset by anything but its driver, as by a lost link, loses all of it.
  struct Health {
    // The command and status registers as read.
    uint16_t command = 0;
    uint16_t status = 0;

    // Memory decoding and bus mastering are on.
    bool access = false;

    // Messages of the kind programVectors chose are on, and not masked as a whole.
    bool enabled = false;

    // Vector 0 is unmasked, and sends what `expected` says.
    bool unmasked = false;
    bool matches = false;

    // The function has a message for vector 0 that a mask holds back: MSI-X's pending bit, or MSI's
    // where the function can mask its vectors.
    bool pending = false;
  };

  // Reads the above, after programVectors chose a kind of message, through the same windows.
  // MSI-X's pending bit is read only where its window is one the driver mapped: usually the
  // table's.
  Health health(volatile uint8_t *const *bars, const Message &expected) const;

private:
  enum class Selection { kNone, kMsix, kMsi };

  volatile uint8_t *configuration_ = nullptr;
  uint16_t msixCapability_ = 0;
  uint16_t msiCapability_ = 0;
  uint8_t msixBar_ = 0;
  uint32_t msixOffset_ = 0;
  uint8_t pendingBar_ = 0;
  uint32_t pendingOffset_ = 0;
  unsigned msixTableSize_ = 0;
  uint32_t needed_ = 0;
  Selection selected_ = Selection::kNone;
};
} // namespace desktop::pci
