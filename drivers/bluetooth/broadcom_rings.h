/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The memory a Broadcom Bluetooth controller shares
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from Linux's hci_bcm4377.c, under its MIT license.
 * Copyright (C) The Asahi Linux Contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#pragma once
#include <algorithm>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <optional>
#include <span>
#include <utility>

// The rings through which packets reach a Broadcom controller on PCIe and come from it, in memory
// both share. Kept apart from the transport so it can be tested on the build machine. See
// drivers/bluetooth.md#the-broadcom-transport.
namespace desktop::bluetooth::broadcom {
// The rings that carry something. The host puts an entry for each packet in a *transfer ring*, and
// the controller says it took it in a *completion ring*. What the controller sends is an entry in
// a completion ring too, which answers one of the transfer rings that lead to the host: of those
// the host only says how many more it has room for and, for data, which buffers they may use.
// Their numbers, doorbells and which completion ring answers each are the firmware's.
enum class Transfer : uint16_t {
  kControl = 0,
  kCommands = 1,
  kEvents = 2,
  kVoiceOut = 3,
  kVoiceIn = 4,
  kDataOut = 5,
  kDataIn = 6,
};

class Rings {
public:
  // The most of each that fits: an event or command with its header, voice, and data.
  static constexpr size_t kLongestEvent = 257;
  static constexpr size_t kLongestVoice = 258;
  static constexpr size_t kLongestData = 1032;

  // Rings a doorbell of the controller's with a ring's new head.
  using Doorbell = std::function<void(uint16_t doorbell, uint16_t head)>;

  // Orders what the host wrote to the memory with what the controller then sees.
  using Fence = void (*)();

  // Uses kSize bytes at `memory`, which the controller has at `address`.
  Rings(uint8_t *memory, uint64_t address, Doorbell doorbell, Fence fence)
      : memory_(memory), address_(address), doorbell_(std::move(doorbell)), fence_(fence) {}

  // Empties the memory and describes it in the context, for a controller that has just started.
  // The control ring is there from then on, and the others are to be made.
  void reset();

  // Where the controller finds the context.
  uint64_t context() const { return address_ + kContext; }

  // The other rings are made one after another, by kSteps messages on the control ring, each once
  // the one before was taken: `make` sends one and returns its number, which `poll` hands to
  // `taken`, and then `made` starts the ring's use.
  static constexpr unsigned kSteps = 10;
  std::optional<uint16_t> make(unsigned step);
  void made(unsigned step);

  // Whether a ring to the controller has room for a packet, and putting one there. Returns the
  // packet's number, or nothing if there is no room or it is too long.
  bool room(Transfer ring) const;
  std::optional<uint16_t> send(Transfer ring, std::span<const uint8_t> packet);

  // Takes what the controller put in the completion rings. `taken` is called with each of the
  // host's packets it took, and `received` with each of its own, which ring it came by, and is
  // given the packet's bytes only for the call. False if anything made no sense, which is skipped.
  using Taken = std::function<void(Transfer ring, uint16_t number)>;
  using Received = std::function<void(Transfer ring, std::span<const uint8_t> packet)>;
  bool poll(const Taken &taken, const Received &received);

  static constexpr unsigned kEntries = 128;

private:
  static constexpr size_t kTransfers = 9;
  static constexpr size_t kCompletions = 6;
  static constexpr size_t kPage = 0x1000;
  static constexpr size_t kEntry = 16;
  static constexpr size_t kMessage = 0x34;

  static constexpr uint8_t kMapped = 1 << 0;
  static constexpr uint8_t kInPlace = 1 << 1;

  // How many packets the host has room for at a time on each ring that leads to it.
  static constexpr uint16_t kRoom = 15;

  struct TransferRing {
    Transfer ring;
    uint16_t doorbell;
    uint16_t completion;
    // What follows each entry in the ring, and the buffer each has elsewhere.
    size_t inPlace;
    size_t buffer;
    // Leads to the host: nothing of it is in memory unless it has buffers.
    bool toHost;
    // Carries voice, whose entries the controller looks for by itself.
    bool voice;
  };
  static constexpr TransferRing kTransferRings[] = {
      {Transfer::kControl, 0, 0, kMessage, 0, false, false},
      {Transfer::kCommands, 1, 1, 260, 0, false, false},
      {Transfer::kEvents, 2, 2, 0, 0, true, false},
      {Transfer::kVoiceOut, 6, 3, 260, 0, false, true},
      {Transfer::kVoiceIn, 6, 4, 0, 0, true, true},
      {Transfer::kDataOut, 3, 1, 0, kLongestData, false, false},
      {Transfer::kDataIn, 4, 2, 0, kLongestData, true, false},
  };
  static constexpr size_t kKinds = std::size(kTransferRings);

  struct CompletionRing {
    uint16_t entries;
    size_t inPlace;
    uint16_t delay;
  };
  static constexpr CompletionRing kCompletionRings[] = {
      {32, 0, 0}, {256, 0, 1000}, {256, 260, 1000}, {128, 0, 0}, {128, 260, 0},
  };
  static constexpr size_t kMadeCompletions = std::size(kCompletionRings) - 1;
  static_assert(kSteps == kMadeCompletions + kKinds - 1);

  // The order the completion rings are looked at in.
  static constexpr uint16_t kOrder[] = {0, 2, 1, 3, 4};

  // Each thing starts a page of its own.
  static constexpr size_t kContext = 0;
  static constexpr size_t kPeripheral = kPage;
  static constexpr size_t kState = 2 * kPage;
  struct Layout {
    size_t completions[std::size(kCompletionRings)];
    size_t rings[kKinds];
    size_t buffers[kKinds];
    size_t size;
  };
  static constexpr Layout kLayout = [] {
    auto pages = [](size_t size) { return (size + kPage - 1) / kPage * kPage; };
    Layout out = {};
    out.size = 3 * kPage;
    for (size_t i = 0; i < std::size(kCompletionRings); ++i) {
      out.completions[i] = out.size;
      out.size += pages(kCompletionRings[i].entries * (kEntry + kCompletionRings[i].inPlace));
    }
    for (size_t i = 0; i < kKinds; ++i) {
      const auto &ring = kTransferRings[i];
      if (!ring.toHost || ring.buffer) {
        out.rings[i] = out.size;
        out.size += pages(kEntries * (kEntry + ring.inPlace));
      }
      if (ring.buffer) {
        out.buffers[i] = out.size;
        out.size += pages(kEntries * ring.buffer);
      }
    }
    return out;
  }();

public:
  static constexpr size_t kSize = kLayout.size;

private:
  // Where each ring has got to. What is filled from `head` on is the writer's, and what is taken
  // from `tail` on is the reader's: the host writes transfer rings, and the controller completion
  // rings.
  struct State {
    uint16_t completionHeads[kCompletions];
    uint16_t completionTails[kCompletions];
    uint16_t transferHeads[kTransfers];
    uint16_t transferTails[kTransfers];
  };

  struct [[gnu::packed]] Context {
    uint16_t version;
    uint16_t size;
    uint32_t capabilities;
    uint64_t peripheral;
    uint64_t completionHeads;
    uint64_t transferTails;
    uint64_t completionTails;
    uint64_t transferHeads;
    uint16_t completionCount;
    uint16_t transferCount;
    uint64_t controlCompletion;
    uint64_t control;
    uint16_t controlEntries;
    uint16_t controlCompletionEntries;
    uint16_t controlDoorbell;
    uint16_t controlCompletionDoorbell;
    uint16_t controlMessage;
    uint16_t controlCompletionMessage;
    uint8_t controlBefore;
    uint8_t controlAfter;
    uint8_t controlCompletionBefore;
    uint8_t controlCompletionAfter;
    uint32_t reserved1;
    uint64_t scratch;
    uint32_t scratchSize;
    uint32_t reserved2;
  };
  static_assert(sizeof(Context) == 0x68);

  struct [[gnu::packed]] TransferEntry {
    uint8_t flags;
    uint16_t length;
    uint8_t reserved1;
    uint64_t address;
    uint16_t number;
    uint16_t reserved2;
  };
  static_assert(sizeof(TransferEntry) == kEntry);

  struct [[gnu::packed]] CompletionEntry {
    uint8_t flags;
    uint8_t reserved1;
    uint16_t ring;
    uint16_t number;
    uint32_t length;
    uint8_t reserved2[6];
  };
  static_assert(sizeof(CompletionEntry) == kEntry);

  struct [[gnu::packed]] MakeCompletionRing {
    uint8_t type;
    uint8_t before;
    uint8_t after;
    uint8_t reserved1;
    uint16_t ring;
    uint16_t again;
    uint64_t address;
    uint16_t entries;
    uint32_t allSet;
    uint8_t reserved2[6];
    uint16_t message;
    uint16_t delay;
    uint32_t bytes;
    uint8_t reserved3[16];
  };
  static_assert(sizeof(MakeCompletionRing) == kMessage);

  struct [[gnu::packed]] MakeTransferRing {
    uint8_t type;
    uint8_t before;
    uint8_t after;
    uint8_t reserved1;
    uint16_t ring;
    uint16_t again;
    uint64_t address;
    uint8_t reserved2[8];
    uint16_t entries;
    uint16_t completion;
    uint16_t doorbell;
    uint16_t flags;
    uint8_t reserved3[20];
  };
  static_assert(sizeof(MakeTransferRing) == kMessage);

  static constexpr size_t indexOf(Transfer ring) { return static_cast<size_t>(ring); }
  static constexpr uint16_t next(uint16_t at, uint16_t entries) {
    return static_cast<uint16_t>((at + 1) % entries);
  }

  // Each index is read and written whole, since the controller has it too.
  volatile State &state() const { return *reinterpret_cast<volatile State *>(memory_ + kState); }

  uint16_t numberOf(size_t kind, unsigned slot) const {
    return static_cast<uint16_t>((generations_[kind] << 8) | slot);
  }
  std::optional<unsigned> slotOf(size_t kind, uint16_t number) const {
    auto slot = number & 0xffu;
    return (((number >> 8) == generations_[kind]) && (slot < kEntries)) ? std::optional(slot)
                                                                        : std::nullopt;
  }

  bool complete(uint16_t completion, uint16_t at, const Taken &taken, const Received &received);

  uint8_t *memory_;
  uint64_t address_;
  Doorbell doorbell_;
  Fence fence_;
  bool completionMade_[std::size(kCompletionRings)] = {};
  bool transferMade_[kKinds] = {};
  // Which of a ring's entries hold a packet not yet taken, and how often the ring has been made,
  // which its packets' numbers say, so that an answer to one from before is not mistaken.
  std::bitset<kEntries> used_[kKinds];
  uint8_t generations_[kKinds] = {};
};

inline void Rings::reset() {
  std::memset(memory_, 0, kSize);
  for (auto &made : completionMade_) {
    made = false;
  }
  for (size_t i = 0; i < kKinds; ++i) {
    transferMade_[i] = false;
    used_[i].reset();
  }
  completionMade_[0] = transferMade_[0] = true;
  ++generations_[0];

  Context context = {};
  context.version = 1;
  context.size = sizeof(Context);
  context.capabilities = 2;
  context.peripheral = address_ + kPeripheral;
  context.completionHeads = address_ + kState + offsetof(State, completionHeads);
  context.completionTails = address_ + kState + offsetof(State, completionTails);
  context.transferHeads = address_ + kState + offsetof(State, transferHeads);
  context.transferTails = address_ + kState + offsetof(State, transferTails);
  context.completionCount = kCompletions;
  context.transferCount = kTransfers;
  context.controlCompletion = address_ + kLayout.completions[0];
  context.controlCompletionEntries = kCompletionRings[0].entries;
  context.controlCompletionDoorbell = 0xffff;
  context.control = address_ + kLayout.rings[0];
  context.controlEntries = kEntries;
  context.controlDoorbell = kTransferRings[0].doorbell;
  context.controlAfter = kMessage / 4;
  std::memcpy(memory_ + kContext, &context, sizeof(context));
  fence_();
}

inline std::optional<uint16_t> Rings::make(unsigned step) {
  constexpr uint8_t kMakeTransferRing = 1, kMakeCompletionRing = 2;
  constexpr uint16_t kNothingInMemory = 1 << 7, kVoice = 1 << 8;
  uint8_t bytes[kMessage];
  if (step < kMadeCompletions) {
    auto number = static_cast<uint16_t>(step + 1);
    const auto &ring = kCompletionRings[number];
    MakeCompletionRing message = {};
    message.type = kMakeCompletionRing;
    message.after = static_cast<uint8_t>(ring.inPlace / 4);
    message.ring = message.again = number;
    message.address = address_ + kLayout.completions[number];
    message.entries = ring.entries;
    message.allSet = message.bytes = 0xffffffff;
    message.delay = ring.delay;
    std::memcpy(bytes, &message, sizeof(message));
  } else if (step < kSteps) {
    auto kind = step - kMadeCompletions + 1;
    const auto &ring = kTransferRings[kind];
    auto inMemory = !ring.toHost || ring.buffer;
    MakeTransferRing message = {};
    message.type = kMakeTransferRing;
    message.after = static_cast<uint8_t>(ring.inPlace / 4);
    message.ring = message.again = static_cast<uint16_t>(ring.ring);
    message.address = inMemory ? address_ + kLayout.rings[kind] : 0;
    message.entries = kEntries;
    message.completion = ring.completion;
    message.doorbell = ring.doorbell;
    message.flags =
        static_cast<uint16_t>((inMemory ? 0 : kNothingInMemory) | (ring.voice ? kVoice : 0));
    ++generations_[kind];
    std::memcpy(bytes, &message, sizeof(message));
  } else {
    return std::nullopt;
  }
  return send(Transfer::kControl, bytes);
}

inline void Rings::made(unsigned step) {
  if (step < kMadeCompletions) {
    completionMade_[step + 1] = true;
    return;
  }
  auto kind = step - kMadeCompletions + 1;
  const auto &ring = kTransferRings[kind];
  transferMade_[kind] = true;
  if (!ring.toHost) {
    return;
  }
  if (ring.buffer) {
    for (unsigned i = 0; i < kEntries; ++i) {
      TransferEntry entry = {};
      entry.flags = kMapped;
      entry.length = static_cast<uint16_t>(ring.buffer);
      entry.address = address_ + kLayout.buffers[kind] + i * ring.buffer;
      entry.number = numberOf(kind, i);
      std::memcpy(memory_ + kLayout.rings[kind] + i * kEntry, &entry, sizeof(entry));
    }
  }
  fence_();
  state().transferHeads[kind] = kRoom;
  fence_();
  doorbell_(ring.doorbell, kRoom);
}

inline bool Rings::room(Transfer ring) const {
  auto kind = indexOf(ring);
  return transferMade_[kind] && !used_[kind].all() &&
         (next(state().transferHeads[kind], kEntries) != state().transferTails[kind]);
}

inline std::optional<uint16_t> Rings::send(Transfer which, std::span<const uint8_t> packet) {
  auto kind = indexOf(which);
  const auto &ring = kTransferRings[kind];
  if (ring.toHost || (packet.size() > std::max(ring.inPlace, ring.buffer)) || !room(which)) {
    return std::nullopt;
  }

  unsigned slot = 0;
  while (used_[kind].test(slot)) {
    ++slot;
  }
  used_[kind].set(slot);

  uint16_t head = state().transferHeads[kind];
  auto *at = memory_ + kLayout.rings[kind] + head * (kEntry + ring.inPlace);
  TransferEntry entry = {};
  entry.length = static_cast<uint16_t>(packet.size());
  entry.number = numberOf(kind, slot);
  if (ring.inPlace) {
    entry.flags = kInPlace;
    std::memcpy(at + kEntry, packet.data(), packet.size());
  } else {
    entry.flags = kMapped;
    entry.address = address_ + kLayout.buffers[kind] + slot * ring.buffer;
    std::memcpy(memory_ + kLayout.buffers[kind] + slot * ring.buffer, packet.data(), packet.size());
  }
  std::memcpy(at, &entry, sizeof(entry));

  fence_();
  head = next(head, kEntries);
  state().transferHeads[kind] = head;
  fence_();
  if (!ring.voice) {
    doorbell_(ring.doorbell, head);
  }
  return numberOf(kind, slot);
}

inline bool Rings::complete(uint16_t completion, uint16_t at, const Taken &taken,
                            const Received &received) {
  const auto &ring = kCompletionRings[completion];
  const auto *bytes = memory_ + kLayout.completions[completion] + at * (kEntry + ring.inPlace);
  CompletionEntry entry;
  std::memcpy(&entry, bytes, sizeof(entry));
  if ((entry.ring >= kKinds) || (kTransferRings[entry.ring].completion != completion) ||
      !transferMade_[entry.ring]) {
    return false;
  }

  auto kind = entry.ring;
  const auto &transfer = kTransferRings[kind];
  auto slot = slotOf(kind, entry.number);
  if (!transfer.toHost) {
    if (!slot || !used_[kind].test(*slot)) {
      return false;
    }
    used_[kind].reset(*slot);
    taken(transfer.ring, numberOf(kind, *slot));
    return true;
  }

  auto whole = true;
  if (transfer.buffer && (entry.flags & kMapped)) {
    whole = slot && (entry.length <= transfer.buffer);
    if (whole) {
      received(transfer.ring,
               {memory_ + kLayout.buffers[kind] + *slot * transfer.buffer, entry.length});
    }
  } else {
    whole = entry.length <= ring.inPlace;
    if (whole) {
      received(transfer.ring, {bytes + kEntry, entry.length});
    }
  }

  // Room for one more in its place.
  fence_();
  auto head = next(state().transferHeads[kind], kEntries);
  state().transferHeads[kind] = head;
  fence_();
  doorbell_(transfer.doorbell, head);
  return whole;
}

inline bool Rings::poll(const Taken &taken, const Received &received) {
  auto sense = true;
  for (auto completion : kOrder) {
    if (!completionMade_[completion]) {
      continue;
    }
    auto entries = kCompletionRings[completion].entries;
    uint16_t tail = state().completionTails[completion];
    for (;;) {
      uint16_t head = state().completionHeads[completion];
      if (head >= entries) {
        sense = false;
        break;
      }
      if (head == tail) {
        break;
      }
      fence_();
      sense = complete(completion, tail, taken, received) && sense;
      tail = next(tail, entries);
      state().completionTails[completion] = tail;
    }
  }
  return sense;
}
} // namespace desktop::bluetooth::broadcom
