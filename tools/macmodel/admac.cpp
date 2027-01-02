/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model: an audio DMA controller
 *   Desktop Tools
 **********************************************************/
#include "admac.h"

#include "monitor.h"

namespace desktop::macmodel {
namespace {
constexpr uint64_t kChannels = 0x8000;
constexpr uint64_t kChannelStride = 0x200;
constexpr uint64_t kGiven = 0x10000;
constexpr uint64_t kToMemory = 0x4000;
constexpr uint64_t kReports = 0x100;
constexpr uint32_t kDone = 1u << 0;
constexpr uint32_t kQueueEmpty = 1u << 8;
constexpr uint32_t kQueueFull = 1u << 9;

// The controller's own memory for the channels to memory, and where it says how much that is.
constexpr uint64_t kMemorySize = 0x98;
constexpr uint32_t kMemory = 8192;
constexpr uint32_t kReportWanted = 1u << 16;
constexpr uint64_t kRate = 48000;
constexpr uint64_t kSecond = 1000000000;
} // namespace

Admac::Channel *Admac::channelAt(uint64_t number) {
  for (auto &channel : channels_) {
    if (channel.use.frameBytes && (channel.use.number == number)) {
      return &channel;
    }
  }
  fail("a channel of an audio DMA controller that is not to be used,", number);
}

void Admac::updateLine() const {
  auto raised = false;
  for (const auto &channel : channels_) {
    raised = raised || (channel.status & channel.interrupts);
  }
  setLine(line_, raised);
}

// Stops the run if a channel has a part of the controller's memory that another has.
void Admac::needOwnMemory(const Channel &channel) const {
  auto first = channel.buffer & 0xffff;
  auto size = channel.buffer >> 16;
  for (const auto &other : channels_) {
    auto otherFirst = other.buffer & 0xffff;
    auto otherSize = other.buffer >> 16;
    if ((&other != &channel) && other.running &&
        ((other.use.number & 1) == (channel.use.number & 1)) && (first < otherFirst + otherSize) &&
        (otherFirst < first + size)) {
      fail("two audio DMA channels with the same memory, of which one is", channel.use.number);
    }
  }
  if (first + size > kMemory) {
    fail("an audio DMA channel with memory there is not,", channel.buffer);
  }
}

uint32_t Admac::read(uint64_t offset) {
  if (offset == kMemorySize) {
    return kMemory;
  }
  if (offset >= kGiven) {
    // The report of a piece, four words of which only that there is one is used.
    auto at = offset - kGiven - kReports;
    auto &channel = *channelAt((at % kToMemory) / 4 * 2 + at / kToMemory);
    if (((at % kToMemory) % 4) || !channel.reports) {
      fail("an audio DMA controller's report read that is not there, at", offset);
    }
    if (++channel.reportWords == 4) {
      channel.reportWords = 0;
      --channel.reports;
    }
    return 0;
  }
  if (offset < kChannels) {
    fail("a read of an audio DMA controller's register that is not modeled,", offset);
  }
  auto &channel = *channelAt((offset - kChannels) / kChannelStride);
  auto at = (offset - kChannels) % kChannelStride;
  if (at == 0x10 + output_ * 4) {
    return channel.status;
  }
  if (at == 0x20 + output_ * 4) {
    return channel.interrupts;
  }
  switch (at) {
  case 0x70:
    return !channel.count ? kQueueEmpty : (channel.count == kMost) ? kQueueFull : 0;
  case 0x74:
    return channel.reports ? 0 : kQueueEmpty;
  default:
    fail("a read of an audio DMA channel's register that is not modeled,", offset);
  }
}

void Admac::write(uint64_t offset, uint32_t value) {
  if (offset < 0x10) {
    // A bit for each pair of channels, in registers for either direction.
    for (uint32_t pair = 0; pair < 32; ++pair) {
      if (value & (1u << pair)) {
        auto &channel = *channelAt(pair * 2 + offset / 8);
        auto starts = !(offset & 4);
        if (starts) {
          if ((channel.width != ((channel.use.wordBytes / 2) | (channel.use.together << 4))) ||
              !channel.buffer || !channel.burst) {
            fail("an audio DMA channel started that was not told how its samples are,",
                 channel.width);
          }
          needOwnMemory(channel);
        }
        channel.running = starts;
      }
    }
    return;
  }
  if (offset >= kGiven) {
    auto at = offset - kGiven;
    auto &channel = *channelAt((at % kToMemory) / 4 * 2 + at / kToMemory);
    if (((at % kToMemory) % 4) || (channel.count == kMost)) {
      fail("an audio DMA channel given more than it holds, at", offset);
    }
    channel.words[channel.wordCount++] = value;
    if (channel.wordCount < 4) {
      return;
    }
    channel.wordCount = 0;
    Piece piece = {channel.words[0] | (uint64_t{channel.words[1]} << 32), channel.words[2]};
    auto unit = channel.use.together * 2 * channel.use.wordBytes;
    if (!piece.bytes || (piece.bytes % unit) || (piece.bytes % channel.use.frameBytes) ||
        (channel.words[3] != kReportWanted)) {
      fail("an audio DMA channel given a piece that is not whole, of", piece.bytes);
    }
    channel.pieces[(channel.first + channel.count++) % kMost] = piece;
    return;
  }

  if (offset < kChannels) {
    fail("a write to an audio DMA controller's register that is not modeled,", offset);
  }
  auto &channel = *channelAt((offset - kChannels) / kChannelStride);
  auto at = (offset - kChannels) % kChannelStride;
  if (at == 0x10 + output_ * 4) {
    channel.status &= ~value;
  } else if (at == 0x20 + output_ * 4) {
    channel.interrupts = value;
  } else if (at == 0x00) {
    if (channel.running) {
      fail("an audio DMA channel reset while it runs,", offset);
    }
    if (value & 1) {
      channel.count = channel.reports = channel.wordCount = channel.reportWords = 0;
    }
  } else if (at == 0x40) {
    channel.width = value;
  } else if (at == 0x50) {
    channel.buffer = value;
  } else if (at == 0x54) {
    channel.burst = value;
  } else {
    fail("a write to an audio DMA channel's register that is not modeled,", offset);
  }
  updateLine();
}

// Copies the first piece, a part at a time.
void Admac::move(Channel &channel) {
  constexpr uint32_t kPartFrames = 32;
  constexpr uint32_t kMostWords = 6;
  uint32_t samples[kPartFrames * kMostWords];
  const auto &piece = channel.pieces[channel.first];
  auto records = (channel.use.number & 1) != 0;
  for (uint32_t at = 0; at < piece.bytes;) {
    auto left = (piece.bytes - at) / channel.use.frameBytes;
    auto frames = (left < kPartFrames) ? left : kPartFrames;
    if (records) {
      channel.use.make(samples, frames, channel.frames);
    }
    reach_(piece.address + at, samples, frames * channel.use.frameBytes, records);
    if (channel.use.take) {
      channel.use.take(samples, frames);
    }
    at += frames * channel.use.frameBytes;
    channel.frames += frames;
  }
}

uint64_t Admac::advance(uint64_t now) {
  uint64_t next = 0;
  for (auto &channel : channels_) {
    if (!channel.use.frameBytes) {
      continue;
    }
    auto moving = channel.running && channel.use.moves();
    if (moving && !channel.moving) {
      channel.since = now;
    }
    channel.moving = moving;
    while (moving && channel.count) {
      const auto &piece = channel.pieces[channel.first];
      auto ends = channel.since + piece.bytes / channel.use.frameBytes * kSecond / kRate;
      if (ends > now) {
        next = (!next || (ends < next)) ? ends : next;
        break;
      }
      move(channel);
      channel.first = (channel.first + 1) % kMost;
      --channel.count;
      ++channel.reports;
      channel.status |= kDone;
      channel.since = ends;
    }

    // It stands still with nothing left.
    if (!channel.count) {
      channel.since = now;
    }
  }
  updateLine();
  return next;
}

bool Admac::runs(uint32_t number) const {
  for (const auto &channel : channels_) {
    if (channel.use.frameBytes && (channel.use.number == number)) {
      return channel.running;
    }
  }
  return false;
}

void Admac::reset() {
  for (auto &channel : channels_) {
    auto use = channel.use;
    clear(&channel, sizeof(channel));
    channel.use = use;
  }
  updateLine();
}
} // namespace desktop::macmodel
