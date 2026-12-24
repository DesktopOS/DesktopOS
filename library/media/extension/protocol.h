/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What both ends of the media extension protocol share
 *   Desktop Libraries
 **********************************************************/
#pragma once
#include <base/pageset.h>
#include <base/vmar.h>
#include <cstddef>
#include <cstdint>
#include <media/extension.h>
#include <media/streams.h>
#include <media_extension.capnp.h>
#include <optional>

// Transfer buffers, and tracks as messages carry them: what media_extension.capnp's two ends,
// serve.cpp in an extension and client.cpp in Previewer, share. See
// library/media/extensions.md#the-protocol.
namespace desktop::media::extension {

// The largest a transfer buffer grows to: a picture of 8K's 4:4:4 samples at 16 bits is 200 MB.
inline constexpr size_t kLargestBuffer = 512u << 20;

// Bytes this side writes for the other to read, in a pageset it made and maps to write. It is made
// again, larger, when what is to be written does not fit, and the next message to the other side
// carries the new one (give()).
class Outgoing {
public:
  Outgoing() = default;
  Outgoing(const Outgoing &) = delete;
  Outgoing &operator=(const Outgoing &) = delete;

  // Room for `size` bytes from the buffer's start, or null when no buffer that large could be made.
  uint8_t *reserve(size_t size);

  // A handle to the buffer for the other side, made since it was last given, reading it alone or
  // writing it too; none when it has been given already.
  std::optional<base::Pageset> give(bool writable = false);

private:
  base::Pageset pageset_;
  base::Vmar reservation_;
  uint8_t *address_ = nullptr;
  size_t size_ = 0;
  bool given_ = false;
};

// Bytes the other side wrote, in the buffer it gave last, mapped to read (or to write, for a buffer
// this side fills for the other, as Previewer fills an extension's read buffer).
class Incoming {
public:
  Incoming() = default;
  Incoming(const Incoming &) = delete;
  Incoming &operator=(const Incoming &) = delete;

  // Maps a buffer that arrived in place of the last; false when it could not be mapped.
  bool take(base::Pageset pageset, bool writable = false);

  // The `size` bytes from `offset`, or null where they are not all in the buffer.
  uint8_t *at(uint64_t offset, uint64_t size) const;
  uint8_t *at(const ::MediaSpan::Reader &span) const {
    return at(span.getOffset(), span.getSize());
  }

private:
  base::Pageset pageset_;
  base::Vmar reservation_;
  uint8_t *address_ = nullptr;
  size_t size_ = 0;
};

// A track as a message carries it, its configuration written into `buffer` from `offset`, which
// it moves past.
void write(const Track &track, ::MediaTrack::Builder into, uint8_t *buffer, size_t &offset);
void write(const Color &color, ::MediaColor::Builder into);
Color read(::MediaColor::Reader from);

// The track a message carried, its configuration read from `buffer`; false where the configuration
// is not in it.
bool read(::MediaTrack::Reader from, const Incoming &buffer, Track &track);
} // namespace desktop::media::extension
