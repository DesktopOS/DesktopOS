/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Boot loader
 *   TFTP client
 **********************************************************/
#pragma once
#include <stddef.h>
#include <stdint.h>

// The loader's own TFTP client, for reading a file whole from the server that network booted it.
//
// The firmware has a TFTP client, but it sends one block per round trip, and the block size it asks
// for is not always granted: a 1.0 MB/s transfer was measured from a laptop's firmware on a gigabit
// network. This one negotiates the file's size, 1468-byte blocks and a window of several blocks per
// acknowledgement (RFC 2347-2349, 7440), which the servers tools/netboot.py and QEMU use grant or
// decline.
//
// Independent of UEFI so the protocol can be tested on the build machine
// (kernel/machine/pc/efi/tftp_test.cpp). A Transport supplies two operations:
//
//   bool send(uint16_t port, const void *data, size_t size);
//       A datagram to the server's `port`.
//   bool receive(uint16_t &port, void *data, size_t &size);
//       The next datagram from the server, its source port in `port` and `size` in and out. False
//       when nothing arrived before the transport's timeout.
//
//   void renew();
//       Sends from a new local port from now on.
//
// A transport sends from one local port for the length of a transfer, and a different one for each
// transfer and after each renew, so a late datagram from an abandoned transfer cannot be mistaken
// for part of the next, and a server that has not yet seen one abandoned does not take the next
// request for a repeat of it.
namespace desktop::efi::tftp {

constexpr uint16_t kServerPort = 69;

// Blocks as large as one 1500-byte Ethernet frame carries, and as many unacknowledged as a
// firmware's receive queue can reasonably hold.
constexpr uint32_t kBlockSize = 1468;
constexpr uint32_t kWindowSize = 16;

// How many timeouts in a row end a transfer, and how many requests go unanswered before the server
// is taken not to be there.
constexpr unsigned kMaximumTimeouts = 8;
constexpr unsigned kRequestAttempts = 4;

// How many times a transfer that lost its first block is requested again.
constexpr unsigned kRestarts = 3;

enum class Result {
  kSuccess,
  // The server says it has no such file.
  kNotFound,
  // The server answered without the options that let a file be read whole (its size), so the
  // caller should read it another way.
  kUnsupported,
  // Anything else: silence, a server error, a file larger than it said, no memory for it.
  kFailed,
};

struct Statistics {
  uint32_t blockSize = 0;
  uint32_t windowSize = 0;
  uint32_t timeouts = 0;
  // Blocks that arrived ahead of one that was missing, each answered by acknowledging what had
  // arrived so the server resends from there.
  uint32_t gaps = 0;
  // Transfers abandoned and requested again for a lost first block.
  uint32_t restarts = 0;
};

namespace detail {
constexpr uint16_t kReadRequest = 1;
constexpr uint16_t kData = 3;
constexpr uint16_t kAcknowledgement = 4;
constexpr uint16_t kError = 5;
constexpr uint16_t kOptionAcknowledgement = 6;
constexpr uint16_t kErrorFileNotFound = 1;

// The largest datagram accepted: a block and its four-byte header, with room for a server that
// grants more than was asked, which is then refused.
constexpr size_t kPacketSize = 2048;

inline uint16_t read16(const uint8_t *at) { return static_cast<uint16_t>((at[0] << 8) | at[1]); }

inline void write16(uint8_t *at, uint16_t value) {
  at[0] = static_cast<uint8_t>(value >> 8);
  at[1] = static_cast<uint8_t>(value);
}

inline size_t append(uint8_t *packet, size_t at, const char *text) {
  do {
    packet[at++] = static_cast<uint8_t>(*text);
  } while (*text++);
  return at;
}

inline size_t appendNumber(uint8_t *packet, size_t at, uint64_t value) {
  char digits[24];
  unsigned count = 0;
  do {
    digits[count++] = static_cast<char>('0' + value % 10);
    value /= 10;
  } while (value);
  while (count) {
    packet[at++] = static_cast<uint8_t>(digits[--count]);
  }
  packet[at++] = 0;
  return at;
}

inline bool equalIgnoringCase(const char *left, const char *right) {
  for (;; ++left, ++right) {
    auto a = (*left >= 'A' && *left <= 'Z') ? *left - 'A' + 'a' : *left;
    auto b = (*right >= 'A' && *right <= 'Z') ? *right - 'A' + 'a' : *right;
    if (a != b) {
      return false;
    }
    if (!a) {
      return true;
    }
  }
}

// A decimal option value; false unless it is all digits and fits.
inline bool parseNumber(const char *text, uint64_t &value) {
  value = 0;
  if (!*text) {
    return false;
  }
  for (; *text; ++text) {
    if (*text < '0' || *text > '9' || value > (UINT64_MAX - 9) / 10) {
      return false;
    }
    value = value * 10 + static_cast<uint64_t>(*text - '0');
  }
  return true;
}

template <class Transport> void acknowledge(Transport &transport, uint16_t port, uint32_t block) {
  uint8_t packet[4];
  write16(packet, kAcknowledgement);
  write16(packet + 2, static_cast<uint16_t>(block));
  transport.send(port, packet, sizeof(packet));
}
} // namespace detail

// Reads `name` whole. `allocate(size)` returns room for the file once its size is known, or null.
// On success `contents` and `size` describe the file; on any other result nothing is left
// allocated that the caller must free, except that a failure after allocation leaves `contents`
// set, since only the caller knows how to free it.
template <class Transport, class Allocate>
Result read(Transport &transport, const char *name, Allocate &&allocate, void *&contents,
            uint64_t &size, Statistics &statistics) {
  using namespace detail;

  contents = nullptr;
  size = 0;
  statistics = {};

  uint8_t request[512];
  size_t length = 0;
  write16(request, kReadRequest);
  length = 2;
  for (const char *at = name; *at; ++at) {
    if (length >= sizeof(request) - 128) {
      return Result::kFailed;
    }
    request[length++] = static_cast<uint8_t>(*at);
  }
  request[length++] = 0;
  length = append(request, length, "octet");
  length = append(request, length, "tsize");
  length = appendNumber(request, length, 0);
  length = append(request, length, "blksize");
  length = appendNumber(request, length, kBlockSize);
  length = append(request, length, "windowsize");
  length = appendNumber(request, length, kWindowSize);

  uint8_t packet[kPacketSize];
  size_t received = 0;
  uint16_t server = 0;

  // A transfer that loses its first block is abandoned and requested again, a few times.
  for (unsigned restarts = 0;; ++restarts) {
    bool restart = false;
    // The request, until the server answers it. Its answer comes from the port the rest of the
    // transfer uses.
    bool answered = false;
    for (unsigned attempt = 0; attempt < kRequestAttempts && !answered; ++attempt) {
      if (!transport.send(kServerPort, request, length)) {
        return Result::kFailed;
      }
      received = sizeof(packet);
      answered = transport.receive(server, packet, received);
      if (!answered) {
        ++statistics.timeouts;
      }
    }

    if (!answered || received < 4) {
      return Result::kFailed;
    }

    auto opcode = read16(packet);
    if (opcode == kError) {
      return read16(packet + 2) == kErrorFileNotFound ? Result::kNotFound : Result::kFailed;
    }

    // A server that ignores options sends the first block instead, and the file's size is then
    // unknown until its end.
    if (opcode != kOptionAcknowledgement) {
      return Result::kUnsupported;
    }

    uint64_t fileSize = 0;
    bool sized = false;
    uint64_t blockSize = 512;
    uint64_t windowSize = 1;
    packet[received < sizeof(packet) ? received : sizeof(packet) - 1] = 0;
    for (size_t at = 2; at < received;) {
      const auto *option = reinterpret_cast<const char *>(packet + at);
      while (at < received && packet[at]) {
        ++at;
      }
      ++at;
      if (at >= received) {
        break;
      }
      const auto *value = reinterpret_cast<const char *>(packet + at);
      while (at < received && packet[at]) {
        ++at;
      }
      ++at;

      uint64_t number = 0;
      if (!parseNumber(value, number)) {
        return Result::kFailed;
      }
      if (equalIgnoringCase(option, "tsize")) {
        fileSize = number;
        sized = true;
      } else if (equalIgnoringCase(option, "blksize")) {
        blockSize = number;
      } else if (equalIgnoringCase(option, "windowsize")) {
        windowSize = number;
      }
    }

    // Granting more than was asked breaks the protocol, and would overrun the packet buffer.
    if (!blockSize || blockSize > kBlockSize || !windowSize || windowSize > kWindowSize) {
      return Result::kFailed;
    }

    if (!sized) {
      return Result::kUnsupported;
    }

    statistics.blockSize = static_cast<uint32_t>(blockSize);
    statistics.windowSize = static_cast<uint32_t>(windowSize);

    // Allocated once, by the first attempt.
    if (!contents) {
      contents = allocate(fileSize);
      if (!contents) {
        return Result::kFailed;
      }
      size = fileSize;
    } else if (size != fileSize) {
      return Result::kFailed;
    }
    auto *into = static_cast<uint8_t *>(contents);

    // Blocks are counted from one, and numbered on the wire by the low 16 bits of the count, which
    // the server wraps to zero after 65535.
    uint32_t expected = 1;
    uint32_t sinceAcknowledged = 0;

    // Acknowledged one block before the window ends, so the server's next window starts with the
    // last block of this one, which is then sent twice. A server resends a window only for an
    // acknowledgement that moves it forward, so a client that acknowledges whole windows cannot
    // recover the first block of one: repeating the acknowledgement before it moves nothing, and
    // the server waits out its own timer instead, a second or more with dnsmasq. On the laptop a
    // block went missing that way about once in 5000, which cost more than the transfer. Starting
    // each window with a block already held means the first can be lost harmlessly, and any other
    // loss is acknowledged up to a block the server has not yet had acknowledged, so it resends
    // at once. The cost is one block in each window sent twice.
    const uint64_t acknowledgeEvery = windowSize > 1 ? windowSize - 1 : 1;
    // The block a gap was last reported before, so a gap is reported once however many blocks
    // arrive past it.
    uint32_t gapReported = 0;
    unsigned timeouts = 0;
    detail::acknowledge(transport, server, 0);

    for (;;) {
      uint16_t from = 0;
      received = sizeof(packet);
      if (!transport.receive(from, packet, received)) {
        ++statistics.timeouts;
        if (++timeouts >= kMaximumTimeouts) {
          return Result::kFailed;
        }

        // Says again what has arrived, in case the last acknowledgement was lost. A server that saw
        // it resends the window on its own timer.
        detail::acknowledge(transport, server, expected - 1);
        sinceAcknowledged = 0;
        continue;
      }

      if (from != server || received < 4) {
        continue;
      }

      opcode = read16(packet);
      if (opcode == kError) {
        return Result::kFailed;
      }
      if (opcode != kData) {
        continue;
      }

      auto distance = static_cast<uint16_t>(read16(packet + 2) - static_cast<uint16_t>(expected));
      if (distance) {
        // Behind is a block sent again, already placed. Ahead is a gap: one went missing, so say
        // where, once, and the server resends from there.
        //
        // Except for the first block, which no earlier window repeats. Acknowledging block zero
        // again moves nothing, so the server would wait out its timer; asking for the file again
        // costs a round trip instead.
        if (distance < 0x8000 && expected == 1 && restarts < kRestarts) {
          uint8_t abandon[] = {0, kError, 0, 0, 0};
          transport.send(server, abandon, sizeof(abandon));
          transport.renew();
          ++statistics.restarts;
          restart = true;
          break;
        }
        if (distance < 0x8000 && gapReported != expected) {
          ++statistics.gaps;
          detail::acknowledge(transport, server, expected - 1);
          gapReported = expected;
          sinceAcknowledged = 0;
        }
        continue;
      }

      auto offset = static_cast<uint64_t>(expected - 1) * blockSize;
      auto bytes = received - 4;
      if (bytes > blockSize || offset + bytes > fileSize) {
        return Result::kFailed;
      }

      for (size_t at = 0; at < bytes; ++at) {
        into[offset + at] = packet[4 + at];
      }

      // Only progress resets the count. A server whose every resend loses the same block still
      // sends the blocks after it, which must not keep the transfer alive forever.
      timeouts = 0;

      // A short block is the last, including an empty one after a file that fills its last block.
      if (bytes < blockSize) {
        detail::acknowledge(transport, server, expected);
        return offset + bytes == fileSize ? Result::kSuccess : Result::kFailed;
      }

      ++expected;
      if (++sinceAcknowledged == acknowledgeEvery) {
        detail::acknowledge(transport, server, expected - 1);
        sinceAcknowledged = 0;
      }
    }

    if (!restart) {
      return Result::kFailed;
    }
  }
}
} // namespace desktop::efi::tftp
