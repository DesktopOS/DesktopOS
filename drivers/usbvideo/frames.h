/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pictures from a USB camera's payloads
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

// Puts a camera's pictures together from the payloads it sends (UVC 1.5, 2.4.3): each a short
// header and a part of a picture. The header's frame ID flips from one picture to the next, and one
// bit marks the last payload of a picture, which a camera may leave out. Tested on the build
// machine.
namespace desktop::usb_video {

// Where pictures go.
class FrameSink {
public:
  virtual ~FrameSink() = default;

  // A picture begins. Answers where its bytes go, with room for the assembler's capacity.
  virtual uint8_t *begin() = 0;

  // The picture has `length` bytes, and is `whole` if nothing of it is known to be missing.
  virtual void finish(size_t length, bool whole) = 0;
};

class FrameAssembler {
public:
  // `exact` is the length of an uncompressed picture, or zero for JPEG.
  FrameAssembler(FrameSink &sink, size_t capacity, size_t exact)
      : sink_(sink), capacity_(capacity), exact_(exact) {}

  // A whole payload, as an isochronous packet is.
  void payload(std::span<const uint8_t> bytes) {
    auto header = readHeader(bytes);
    if (header) {
      append(bytes.subspan(header));
      ended();
    }
  }

  // A transfer of a bulk endpoint, whose payloads span transfers of `transfer` bytes: each ends
  // with a transfer that is not full, or once it has the `largest` bytes negotiated.
  void bulk(std::span<const uint8_t> bytes, size_t transfer, size_t largest) {
    auto short_ = bytes.size() < transfer;
    if (!inPayload_) {
      auto header = readHeader(bytes);
      if (header) {
        inPayload_ = true;
        received_ = bytes.size();
        bytes = bytes.subspan(header);
      } else {
        bytes = {};
      }
    } else {
      received_ += bytes.size();
    }
    if (!inPayload_) {
      return;
    }
    append(bytes);
    if (short_ || (received_ >= largest)) {
      inPayload_ = false;
      ended();
    }
  }

  // Something the camera sent did not arrive.
  void lost() { whole_ = false; }

private:
  static constexpr uint8_t kFrameId = 1 << 0;
  static constexpr uint8_t kEndOfFrame = 1 << 1;
  static constexpr uint8_t kError = 1 << 6;

  // Reads a payload's header, beginning or ending a picture as it says. The header's length, or
  // zero for a payload to ignore.
  size_t readHeader(std::span<const uint8_t> bytes) {
    if ((bytes.size() < 2) || (bytes[0] < 2) || (bytes[0] > bytes.size())) {
      return 0;
    }
    auto flags = bytes[1];
    auto id = static_cast<int>(flags & kFrameId);

    // The next picture began, so the one before it ended, its last payload unmarked or lost.
    if (into_ && (id != id_)) {
      close();
    }

    // What follows a picture's last payload with the same frame ID is nothing of the next one.
    if (!into_ && (id == id_)) {
      return 0;
    }
    if (!into_) {
      into_ = sink_.begin();
      length_ = 0;
      whole_ = true;
      id_ = id;
    }
    if (flags & kError) {
      whole_ = false;
    }
    last_ = (flags & kEndOfFrame) != 0;
    return bytes[0];
  }

  void append(std::span<const uint8_t> bytes) {
    auto taken = std::min(bytes.size(), capacity_ - length_);
    memcpy(into_ + length_, bytes.data(), taken);
    length_ += taken;
    if (taken < bytes.size()) {
      whole_ = false;
    }
  }

  // A payload ended, and the picture with it if it was its last.
  void ended() {
    if (last_) {
      close();
    }
  }

  void close() {
    auto complete =
        exact_ ? length_ == exact_ : (length_ > 4) && (into_[0] == 0xff) && (into_[1] == 0xd8);
    into_ = nullptr;
    sink_.finish(length_, whole_ && complete);
  }

  FrameSink &sink_;
  size_t capacity_;
  size_t exact_;

  // The picture being put together, if there is one, and the frame ID of the last begun.
  uint8_t *into_ = nullptr;
  size_t length_ = 0;
  bool whole_ = false;
  bool last_ = false;
  int id_ = -1;

  // A bulk payload under way, and its bytes so far.
  bool inPayload_ = false;
  size_t received_ = 0;
};
} // namespace desktop::usb_video
