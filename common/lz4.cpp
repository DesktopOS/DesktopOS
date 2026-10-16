/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   LZ4 block compression
 *   Desktop Common Component
 **********************************************************/
#include <cstring>
#include <desktop/lz4.h>

namespace desktop {
namespace {

// The format's own numbers. A match is at least four bytes because a shorter one costs more to
// describe than to copy; the last five bytes of a block are always literals and no match may end
// within twelve of the end, which is what lets a decompressor copy in wide steps.
constexpr size_t kMinimumMatch = 4;
constexpr size_t kLastLiterals = 5;
constexpr size_t kMatchLimit = 12;
constexpr size_t kMaximumOffset = 65535;

// Four bytes of input, as one number. Little endian by construction rather than by cast, so that
// the table behaves the same however the machine is built.
uint32_t sequenceAt(const uint8_t *data) {
  return static_cast<uint32_t>(data[0]) | (static_cast<uint32_t>(data[1]) << 8) |
         (static_cast<uint32_t>(data[2]) << 16) | (static_cast<uint32_t>(data[3]) << 24);
}

// Knuth's multiplicative hash, taken to twelve bits. Collisions are ordinary and cost a match
// rather than correctness, because a hit is verified against the bytes themselves -- which is the
// one place this cannot follow tools/lz4.py, whose dictionary is keyed on the bytes and so never
// collides at all. The two therefore find slightly different matches and produce slightly
// different blocks, both of which are the same format and expand to the same input.
unsigned hashOf(uint32_t sequence) { return (sequence * 2654435761u) >> 20; }

// Writes into a bounded buffer and remembers whether it ever could not. Checking at each append
// rather than working out the worst case up front: the worst case is larger than any input worth
// compressing, so a caller told no in advance would be told no about blocks that fit.
class Writer {
public:
  Writer(uint8_t *into, size_t capacity) : into_(into), capacity_(capacity) {}

  void byte(uint8_t value) {
    if (at_ >= capacity_) {
      overflowed_ = true;
      return;
    }

    into_[at_++] = value;
  }

  void bytes(const uint8_t *from, size_t length) {
    if (length > capacity_ - at_) {
      overflowed_ = true;
      return;
    }

    memcpy(into_ + at_, from, length);
    at_ += length;
  }

  // The "and more" bytes a nibble of fifteen introduces, each adding itself and 255 meaning that
  // another follows.
  void extend(size_t value) {
    while (value >= 255) {
      byte(255);
      value -= 255;
    }

    byte(static_cast<uint8_t>(value));
  }

  // Whether this has already run out of room, so that a caller which is going to be refused can
  // stop searching rather than compressing the rest of an input it will throw away. The kernel
  // rejects a page that will not fit its largest size class, and that is the common case.
  bool overflowed() const { return overflowed_; }

  size_t length() const { return overflowed_ ? 0 : at_; }

private:
  uint8_t *into_;
  size_t capacity_;
  size_t at_ = 0;
  bool overflowed_ = false;
};
} // namespace

size_t lz4Compress(const uint8_t *from, size_t length, uint8_t *into, size_t capacity,
                   Lz4Table &table) {
  if (length > kLz4MaximumInput) {
    return 0;
  }

  memset(&table, 0, sizeof(table));

  Writer out(into, capacity);
  size_t anchor = 0;
  size_t at = 0;

  // Nothing may match within kMatchLimit of the end, so an input no longer than that is literals
  // and nothing else. Written as an addition because the subtraction would wrap.
  while ((at + kMatchLimit < length) && !out.overflowed()) {
    auto sequence = sequenceAt(from + at);
    auto slot = hashOf(sequence);
    auto entry = table.at[slot];
    table.at[slot] = static_cast<uint16_t>(at + 1);

    // A collision, or a match too far back for an offset to reach. The bytes are compared because
    // the table is a hash and not a dictionary, so a slot answering is not yet a match.
    //
    // Nothing reaches the offset limit as things stand: an input of kLz4MaximumInput whose last
    // twelve bytes hold no match cannot put two positions more than 65440 apart. The test is what
    // keeps that bound and this field from ever disagreeing if the bound is raised.
    if (!entry || (sequenceAt(from + entry - 1) != sequence) ||
        ((at - (entry - 1)) > kMaximumOffset)) {
      ++at;
      continue;
    }

    auto found = static_cast<size_t>(entry - 1);

    // How far the match runs, stopping short of the literals the end has to keep.
    auto match = kMinimumMatch;
    auto limit = length - kLastLiterals - at;
    while ((match < limit) && (from[found + match] == from[at + match])) {
      ++match;
    }

    auto literals = at - anchor;
    auto token =
        static_cast<uint8_t>(((literals < 15 ? literals : 15) << 4) |
                             ((match - kMinimumMatch) < 15 ? (match - kMinimumMatch) : 15));
    out.byte(token);

    if (literals >= 15) {
      out.extend(literals - 15);
    }

    out.bytes(from + anchor, literals);

    auto offset = at - found;
    out.byte(static_cast<uint8_t>(offset));
    out.byte(static_cast<uint8_t>(offset >> 8));

    if ((match - kMinimumMatch) >= 15) {
      out.extend(match - kMinimumMatch - 15);
    }

    at += match;
    anchor = at;
  }

  if (out.overflowed()) {
    return 0;
  }

  // Whatever is left, as literals. A sequence with no match is how a block ends.
  auto literals = length - anchor;
  out.byte(static_cast<uint8_t>((literals < 15 ? literals : 15) << 4));
  if (literals >= 15) {
    out.extend(literals - 15);
  }

  out.bytes(from + anchor, literals);
  return out.length();
}

bool lz4Expand(const uint8_t *from, size_t fromLength, uint8_t *into, size_t length) {
  size_t at = 0;
  size_t out = 0;

  // The extension bytes a nibble of fifteen introduces, each adding itself and 255 meaning "and
  // more". Written once because the two nibbles use it identically.
  auto more = [&](size_t &value) {
    while (at < fromLength) {
      auto byte = from[at++];
      value += byte;
      if (byte != 255) {
        return true;
      }
    }

    return false;
  };

  while (at < fromLength) {
    auto token = from[at++];

    size_t literals = token >> 4;
    if ((literals == 15) && !more(literals)) {
      return false;
    }

    if ((literals > fromLength - at) || (literals > length - out)) {
      return false;
    }

    memcpy(into + out, from + at, literals);
    at += literals;
    out += literals;

    // A sequence with no match is how a block ends.
    if (at == fromLength) {
      break;
    }

    if (fromLength - at < 2) {
      return false;
    }

    size_t offset = static_cast<size_t>(from[at]) | (static_cast<size_t>(from[at + 1]) << 8);
    at += 2;

    if (!offset || (offset > out)) {
      return false;
    }

    size_t match = static_cast<size_t>(token & 15) + kMinimumMatch;
    if (((token & 15) == 15) && !more(match)) {
      return false;
    }

    if (match > length - out) {
      return false;
    }

    auto start = out - offset;
    if (offset >= match) {
      // The ordinary case, where what is being copied and what it is being copied into do not
      // touch.
      memcpy(into + out, into + start, match);
    } else {
      // A byte at a time, because the match overlaps its own destination -- which is how a run of
      // one repeated byte is expressed, and is the reason this cannot always be a memcpy.
      for (size_t index = 0; index < match; ++index) {
        into[out + index] = into[start + index];
      }
    }

    out += match;
  }

  return out == length;
}
} // namespace desktop
