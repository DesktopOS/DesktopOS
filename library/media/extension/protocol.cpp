/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What both ends of the media extension protocol share
 *   Desktop Libraries
 **********************************************************/
#include "protocol.h"
#include <algorithm>
#include <cstring>
#include <exception>
#include <unistd.h>

namespace desktop::media::extension {
namespace {

// The least a buffer is made, so small packets do not make one after another.
constexpr size_t kLeastBuffer = 256u << 10;

size_t pages(size_t size) {
  auto page = static_cast<size_t>(::sysconf(_SC_PAGESIZE));
  return (size + page - 1) / page * page;
}
} // namespace

uint8_t *Outgoing::reserve(size_t size) {
  if (size <= size_ && address_) {
    return address_;
  }
  if (size > kLargestBuffer) {
    return nullptr;
  }
  // Twice what is needed, so a stream growing a little at a time makes few.
  auto made = pages(std::clamp(size * 2, kLeastBuffer, kLargestBuffer));
  try {
    auto pageset = base::PagesetRef::create(made);
    pageset.alloc(0, made);
    auto reservation = base::Vmar::reserve(kCurrentAddressSpace, made);
    auto address = reservation.map(pageset, made, MemoryPermissions::kReadWrite,
                                   MemoryCache::kWriteBack, 0, reservation.start());
    pageset_ = std::move(pageset);
    reservation_ = std::move(reservation);
    address_ = reinterpret_cast<uint8_t *>(address);
    size_ = made;
    given_ = false;
  } catch (const std::exception &) {
    return nullptr;
  }
  return address_;
}

std::optional<base::Pageset> Outgoing::give(bool writable) {
  if (given_ || !pageset_.valid()) {
    return std::nullopt;
  }
  auto rights = PagesetRights::kTransfer | PagesetRights::kObserve | PagesetRights::kRead;
  if (writable) {
    rights = rights | PagesetRights::kWrite;
  }
  try {
    auto handed = pageset_.duplicate(rights);
    given_ = true;
    return handed;
  } catch (const std::exception &) {
    return std::nullopt;
  }
}

bool Incoming::take(base::Pageset pageset, bool writable) {
  if (!pageset.valid()) {
    return false;
  }
  try {
    auto size = pageset.size();
    if (size == 0 || size > kLargestBuffer) {
      return false;
    }
    auto reservation = base::Vmar::reserve(kCurrentAddressSpace, size);
    auto address = reservation.map(
        pageset, size, writable ? MemoryPermissions::kReadWrite : MemoryPermissions::kRead,
        MemoryCache::kWriteBack, 0, reservation.start());
    pageset_ = std::move(pageset);
    reservation_ = std::move(reservation);
    address_ = reinterpret_cast<uint8_t *>(address);
    size_ = size;
  } catch (const std::exception &) {
    return false;
  }
  return true;
}

uint8_t *Incoming::at(uint64_t offset, uint64_t size) const {
  if (!address_ || offset > size_ || size > size_ - offset) {
    return nullptr;
  }
  return address_ + offset;
}

void write(const Color &color, ::MediaColor::Builder into) {
  into.setPrimaries(color.primaries);
  into.setTransfer(color.transfer);
  into.setMatrix(color.matrix);
  into.setFullRange(color.fullRange);
  into.setPeak(color.peak);
}

Color read(::MediaColor::Reader from) {
  return {from.getPrimaries(), from.getTransfer(), from.getMatrix(), from.getFullRange(),
          from.getPeak()};
}

void write(const Track &track, ::MediaTrack::Builder into, uint8_t *buffer, size_t &offset) {
  into.setVideo(track.video);
  auto name = manifestNameOf(track.codec);
  into.setCodec(capnp::Text::Reader(name.data(), name.size()));
  auto config = into.initConfig();
  config.setOffset(offset);
  config.setSize(track.config.size());
  if (!track.config.empty()) {
    std::memcpy(buffer + offset, track.config.data(), track.config.size());
    offset += track.config.size();
  }
  into.setTag(track.tag);
  into.setWidth(track.width);
  into.setHeight(track.height);
  into.setRotation(track.rotation);
  write(track.color, into.initColor());
  into.setRate(track.rate);
  into.setChannels(track.channels);
  into.setBits(track.bits);
  into.setBigEndian(track.bigEndian);
  into.setFloating(track.floating);
  into.setBlockAlign(track.blockAlign);
  into.setBitRate(track.bitRate);
  into.setDuration(track.duration);
  into.setDelay(track.delay);
}

bool read(::MediaTrack::Reader from, const Incoming &buffer, Track &track) {
  track.video = from.getVideo();
  auto name = from.getCodec();
  track.codec = codecNamed(std::string_view(name.cStr(), name.size()));
  auto config = from.getConfig();
  if (config.getSize() != 0) {
    const auto *bytes = buffer.at(config);
    if (!bytes) {
      return false;
    }
    track.config.assign(bytes, bytes + config.getSize());
  }
  track.tag = from.getTag();
  track.width = from.getWidth();
  track.height = from.getHeight();
  auto rotation = from.getRotation();
  track.rotation = rotation == 90 || rotation == 180 || rotation == 270 ? rotation : 0;
  track.color = read(from.getColor());
  track.rate = from.getRate();
  track.channels = from.getChannels();
  track.bits = from.getBits();
  track.bigEndian = from.getBigEndian();
  track.floating = from.getFloating();
  track.blockAlign = from.getBlockAlign();
  track.bitRate = from.getBitRate();
  track.duration = from.getDuration();
  track.delay = from.getDelay();
  return true;
}
} // namespace desktop::media::extension
