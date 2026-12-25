/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Voice over USB
 *   Desktop Drivers
 **********************************************************/
#include "usbvoice.h"

#include <algorithm>
#include <base/log.h>
#include <base/pageset.h>
#include <base/rpc/client.h>
#include <base/vmar.h>
#include <bit>
#include <cstring>
#include <utility>

namespace desktop::bluetooth {
namespace {
constexpr size_t kPageSize = 0x1000;
constexpr unsigned kTransferIsochronous = 1;

// The blocks each stream has (usb.capnp's startStream): what arrives in three milliseconds in each
// of one, so little waits in it, and a packet to send in each of the other.
constexpr uint32_t kReadBlocks = 16, kReadPackets = 3;
constexpr uint32_t kSendBlocks = 16, kSendPackets = 12;

// Memory both sides of a stream have.
struct Shared {
  explicit Shared(size_t size)
      : pages(base::PagesetRef::create((size + kPageSize - 1) & ~(kPageSize - 1))) {
    auto rounded = pages.size();
    pages.alloc(0, rounded);
    mapping = base::Vmar::reserve(kCurrentAddressSpace, rounded);
    memory = reinterpret_cast<uint8_t *>(mapping.map(pages, rounded, MemoryPermissions::kReadWrite,
                                                     MemoryCache::kWriteBack, 0, mapping.start()));
  }
  base::Pageset pages;
  base::Vmar mapping;
  uint8_t *memory = nullptr;
};
} // namespace

// The interface while it carries a voice link, and its two streams.
struct UsbVoice::Link {
  Link(base::Executor &executor, base::Channel channel, uint16_t bytes)
      : transport(executor, std::move(channel), rpc::UsbDevice::kInterfaceId), usb(transport),
        bytes(bytes), arriving(size_t{kReadBlocks} * kReadPackets * bytes),
        leaving(size_t{kSendBlocks} * kSendPackets * bytes) {
    transport.start();
  }
  ~Link() { transport.stop(); }

  base::rpc::Client transport;
  rpc::UsbDevice::Client usb;
  uint16_t bytes;
  uint8_t in = 0, out = 0;
  Shared arriving, leaving;
  // The packets a block sends, the blocks being sent, a bit each, and whether one had no room.
  uint32_t packets = 0;
  uint32_t sending = 0;
  bool behind = false;
};

UsbVoice::UsbVoice(base::Executor &executor, std::string name, Deliver deliver)
    : executor_(executor), name_(std::move(name)), deliver_(std::move(deliver)) {}

UsbVoice::~UsbVoice() { *alive_ = false; }

base::Async<bool> UsbVoice::find(rpc::UsbDevice::Client &usb, uint8_t number) {
  usb_ = &usb;
  number_ = number;
  auto alive = alive_;
  auto request = usb.openInterfaceRequest();
  request.setNumber(number);
  auto opened = co_await request.send();
  if (!*alive || !opened.ok()) {
    co_return false;
  }
  base::rpc::Client transport(executor_, opened.handles.device.take(),
                              rpc::UsbDevice::kInterfaceId);
  rpc::UsbDevice::Client device(transport);
  transport.start();
  auto information = co_await device.infoRequest().send();
  if (*alive && information.ok()) {
    for (auto setting : information.results().getInterface().getAlternateSettings()) {
      uint16_t in = 0, out = 0;
      for (auto endpoint : setting.getEndpoints()) {
        if ((endpoint.getAttributes() & 3) == kTransferIsochronous) {
          ((endpoint.getAddress() & 0x80) ? in : out) = endpoint.getMaxPacketSize();
        }
      }
      if (in && out) {
        settings_.push_back({setting.getNumber(), std::min(in, out)});
      }
    }
    std::ranges::sort(settings_, {}, &Setting::bytes);
  }
  transport.stop();
  co_return *alive &&available();
}

void UsbVoice::set(std::optional<Wanted> wanted, std::function<void(bool)> done) {
  wanted_ = wanted;
  done_ = std::move(done);
  ++asked_;
  if (!std::exchange(settling_, true)) {
    executor_.spawn(settle());
  }
}

base::Task UsbVoice::settle() {
  auto alive = alive_;
  while (settled_ != asked_) {
    auto asked = asked_;
    auto wanted = wanted_;
    (void)co_await end();
    auto good = *alive && (!wanted || (co_await begin(*wanted)));
    if (!*alive) {
      co_return;
    }
    settled_ = asked;
    if (settled_ == asked_) {
      if (auto done = std::exchange(done_, nullptr)) {
        done(good);
      }
    }
  }
  settling_ = false;
}

base::Async<bool> UsbVoice::begin(Wanted wanted) {
  auto alive = alive_;
  auto enough = [this](uint16_t bytes) {
    return std::ranges::find_if(
        settings_, [bytes](const auto &each) { return bytes && (each.bytes >= bytes); });
  };
  auto setting = enough(wanted.whole);
  if (setting == settings_.end()) {
    setting = enough(wanted.bytes);
  }
  if (setting == settings_.end()) {
    base::logWarning("%s has no setting for %u bytes of voice a millisecond.", name_.c_str(),
                     wanted.bytes);
    co_return false;
  }
  auto chosen = *setting;

  auto open = usb_->openInterfaceRequest();
  open.setNumber(number_);
  auto opened = co_await open.send();
  if (!*alive || !opened.ok()) {
    co_return false;
  }
  std::shared_ptr<Link> link;
  try {
    link = std::make_shared<Link>(executor_, opened.handles.device.take(), chosen.bytes);
  } catch (...) {
    co_return false;
  }
  auto select = link->usb.selectAlternateRequest();
  select.setSetting(chosen.number);
  auto selected = co_await select.send();
  auto status = selected.status();
  if (selected.ok()) {
    for (auto endpoint : selected.results().getInterface().getEndpoints()) {
      if ((endpoint.getAttributes() & 3) == kTransferIsochronous) {
        ((endpoint.getAddress() & 0x80) ? link->in : link->out) = endpoint.getAddress();
      }
    }
  }
  for (auto in : {true, false}) {
    if (status != SystemCallError::kSuccess) {
      break;
    }
    auto start = link->usb.startStreamRequest();
    start.setEndpoint(in ? link->in : link->out);
    start.setBlockSize((in ? kReadPackets : kSendPackets) * chosen.bytes);
    start.setBlocks(in ? kReadBlocks : kSendBlocks);
    start.handles.buffer = (in ? link->arriving : link->leaving).pages.duplicate();
    auto started = co_await start.send();
    status = started.status();
    if (started.ok() && !in) {
      link->packets = started.results().getPackets();
    }
  }
  if (!*alive) {
    co_return false;
  }
  link_ = link;
  if (status != SystemCallError::kSuccess) {
    base::logWarning("%s would not carry voice: %ld.", name_.c_str(), static_cast<long>(status));
    (void)co_await end();
    co_return false;
  }
  base::logDebug("%s carries voice in setting %u, %u bytes a millisecond.", name_.c_str(),
                 chosen.number, chosen.bytes);
  voice_.follow(wanted.handle);
  executor_.spawn(read(link));
  co_return true;
}

// Back in setting 0 the interface has no bandwidth, and its streams are over.
base::Async<bool> UsbVoice::end() {
  if (auto link = std::exchange(link_, nullptr)) {
    auto select = link->usb.selectAlternateRequest();
    select.setSetting(0);
    (void)co_await select.send();
  }
  co_return true;
}

base::Task UsbVoice::read(std::shared_ptr<Link> link) {
  auto alive = alive_;
  while (link_ == link) {
    auto request = link->usb.nextBlockRequest();
    request.setEndpoint(link->in);
    auto got = co_await request.send();
    if (!*alive || (link_ != link)) {
      co_return;
    }
    if (!got.ok()) {
      base::logWarning("%s stopped carrying voice: %ld.", name_.c_str(),
                       static_cast<long>(got.status()));
      co_return;
    }
    if (got.results().getDropped()) {
      voice_.lost(deliver_);
    }
    const auto *bytes =
        link->arriving.memory + size_t{got.results().getBlock()} * kReadPackets * link->bytes;
    for (auto packet : got.results().getPackets()) {
      if (packet.getLost()) {
        voice_.lost(deliver_);
      } else {
        voice_.take(bytes, packet.getLength(), deliver_);
      }
      bytes += packet.getLength();
    }
  }
}

void UsbVoice::send(std::span<const uint8_t> packet) {
  auto link = link_;
  if (!link || packet.empty()) {
    return;
  }
  auto count = (packet.size() + link->bytes - 1) / link->bytes;
  auto block = static_cast<uint32_t>(std::countr_one(link->sending));
  if ((count > link->packets) || (block >= kSendBlocks)) {
    if (!std::exchange(link->behind, true)) {
      base::logWarning("%s does not take voice as fast as it is sent.", name_.c_str());
    }
    return;
  }
  link->sending |= 1u << block;
  std::memcpy(link->leaving.memory + size_t{block} * kSendPackets * link->bytes, packet.data(),
              packet.size());
  std::vector<uint16_t> lengths(count, link->bytes);
  lengths.back() = static_cast<uint16_t>(packet.size() - (count - 1) * link->bytes);
  executor_.spawn(sendBlock(std::move(link), block, std::move(lengths)));
}

base::Task UsbVoice::sendBlock(std::shared_ptr<Link> link, uint32_t block,
                               std::vector<uint16_t> lengths) {
  auto request = link->usb.sendBlockRequest();
  request.setEndpoint(link->out);
  request.setBlock(block);
  auto list = request.initLengths(static_cast<unsigned>(lengths.size()));
  for (unsigned index = 0; index < lengths.size(); ++index) {
    list.set(index, lengths[index]);
  }
  (void)co_await request.send();
  link->sending &= ~(1u << block);
}
} // namespace desktop::bluetooth
