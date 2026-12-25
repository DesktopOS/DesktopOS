/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HCI over USB
 *   Desktop Drivers
 **********************************************************/
#include "usb.h"

#include <algorithm>
#include <base/log.h>
#include <base/timer.h>
#include <cstring>

namespace desktop::bluetooth {
namespace {
constexpr size_t kPageSize = 0x1000;

// The buffer transfers copy through, a page for each kind of transfer, so none shares another's.
constexpr size_t kCommandOffset = 0;
constexpr size_t kLoaderOffset = kPageSize;
constexpr size_t kEventOffset = 2 * kPageSize;
constexpr size_t kBulkInOffset = 3 * kPageSize;
constexpr size_t kAclOutOffset = 4 * kPageSize;
constexpr size_t kBufferExtent = 5 * kPageSize;

// A bulk IN read takes up to a page, the most a patient transfer moves (usb.capnp): several of the
// controller's ACL packets, or part of one, which the reassembler joins.
constexpr size_t kBulkInSize = kPageSize;

// A command is at most 3 bytes of header and 255 of parameters, as is an ACL packet the
// controller's buffers take; the Intel controller's take 1021 bytes and a header.
constexpr size_t kLongestPacket = kPageSize;

constexpr uint8_t kClassWireless = 0xe0;
constexpr uint8_t kSubclassRadioFrequency = 0x01;
constexpr uint8_t kProtocolBluetooth = 0x01;
constexpr unsigned kTransferBulk = 2;
constexpr unsigned kTransferInterrupt = 3;

// A class request to the device, which is how the HCI USB transport sends a command.
constexpr uint8_t kRequestTypeClassDevice = 0x20;

// Events kept for the loader while nothing reads them; the oldest go first.
constexpr size_t kKeptEvents = 64;

// Failures in a row on an IN endpoint before the device is taken to be unusable.
constexpr int kReadFailures = 3;

bool lost(SystemCallError status) {
  return (status == SystemCallError::kCanceled) || (status == SystemCallError::kNotFound) ||
         (status == SystemCallError::kPeerClosed);
}
} // namespace

UsbController::UsbController(base::Executor &executor, std::string name, base::Channel transport)
    : executor_(executor), name_(std::move(name)), channel_(std::move(transport)),
      voice_(
          executor, name_,
          [this](const uint8_t *packet, size_t length) {
            if (running_ && sco_) {
              sco_(pw::span<const std::byte>(reinterpret_cast<const std::byte *>(packet), length));
            }
          }),
      arrived_(executor), queued_(executor) {}

// The tasks hold `alive_`, so one finishing after this sees it gone and stops.
UsbController::~UsbController() {
  *alive_ = false;
  arrived_.notify();
  queued_.notify();
  if (transport_) {
    transport_->stop();
  }
}

base::Async<bool> UsbController::open() {
  if (!channel_.valid()) {
    co_return false;
  }
  transport_ = std::make_unique<base::rpc::Client>(executor_, std::move(channel_),
                                                   rpc::UsbDevice::kInterfaceId);
  usb_ = std::make_unique<rpc::UsbDevice::Client>(*transport_);
  transport_->start();

  auto information = co_await usb_->infoRequest().send();
  if (!information.ok()) {
    co_return false;
  }
  auto interface = information.results().getInterface();
  if ((interface.getInterfaceClass() != kClassWireless) ||
      (interface.getInterfaceSubclass() != kSubclassRadioFrequency) ||
      (interface.getInterfaceProtocol() != kProtocolBluetooth)) {
    co_return false;
  }
  vendor_ = interface.getDeviceVendor();
  product_ = interface.getDeviceProduct();
  for (auto endpoint : interface.getEndpoints()) {
    auto type = endpoint.getAttributes() & 3;
    auto in = (endpoint.getAddress() & 0x80) != 0;
    if ((type == kTransferInterrupt) && in && !eventsIn_) {
      eventsIn_ = endpoint.getAddress();
      eventPacket_ = endpoint.getMaxPacketSize();
    } else if ((type == kTransferBulk) && in && !bulkIn_) {
      bulkIn_ = endpoint.getAddress();
    } else if ((type == kTransferBulk) && !in && !bulkOut_) {
      bulkOut_ = endpoint.getAddress();
    }
  }
  // The SCO interface shares the class and has only isochronous endpoints.
  if (!eventsIn_ || !eventPacket_ || !bulkIn_ || !bulkOut_) {
    co_return false;
  }

  try {
    buffer_ = base::PagesetRef::create(kBufferExtent);
    buffer_.alloc(0, kBufferExtent);
    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, kBufferExtent);
    memory_ = reinterpret_cast<uint8_t *>(
        mapping_.map(buffer_, kBufferExtent, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack,
                     0, mapping_.start()));
  } catch (...) {
    co_return false;
  }

  // Voice has the interface after this one (Core 5.3, Vol 4, Part B, 2.1).
  (void)co_await voice_.find(*usb_, static_cast<uint8_t>(interface.getInterfaceNumber() + 1));

  updateSuspend();
  executor_.spawn(readEvents());
  executor_.spawn(readBulk());
  executor_.spawn(writeCommands());
  executor_.spawn(writeAcl());
  co_return true;
}

base::Async<UsbController::Io> UsbController::control(size_t offset, size_t length) {
  auto message = usb_->controlRequest();
  message.setRequestType(kRequestTypeClassDevice);
  message.setRequest(0);
  message.setValue(0);
  message.setIndex(0);
  message.setOffset(offset);
  message.setLength(static_cast<uint32_t>(length));
  message.handles.buffer = buffer_.duplicate();
  auto response = co_await message.send();
  if (!response.ok()) {
    co_return Io{response.status(), 0};
  }
  co_return Io{SystemCallError::kSuccess, response.results().getTransferred()};
}

base::Async<UsbController::Io> UsbController::transfer(uint8_t endpoint, size_t offset,
                                                       size_t length, bool patient) {
  auto message = usb_->transferRequest();
  message.setEndpoint(endpoint);
  message.setOffset(offset);
  message.setLength(static_cast<uint32_t>(length));
  message.setPatient(patient);
  message.handles.buffer = buffer_.duplicate();
  auto response = co_await message.send();
  if (!response.ok()) {
    co_return Io{response.status(), 0};
  }
  co_return Io{SystemCallError::kSuccess, response.results().getTransferred()};
}

base::Async<bool> UsbController::clearHalt(uint8_t endpoint) {
  auto message = usb_->clearHaltRequest();
  message.setEndpoint(endpoint);
  co_return (co_await message.send()).ok();
}

void UsbController::fail(const char *why) {
  if (failed_) {
    return;
  }
  failed_ = true;
  base::logError("%s: %s", name_.c_str(), why);
  arrived_.notify();
  queued_.notify();
  if (error_) {
    error_(pw::Status::Unavailable());
  }
}

void UsbController::deliverEvent(const uint8_t *bytes, size_t length) {
  countLinks(bytes, length);
  if (running_ && event_) {
    event_(pw::span<const std::byte>(reinterpret_cast<const std::byte *>(bytes), length));
    return;
  }
  if (kept_.size() == kKeptEvents) {
    kept_.pop_front();
  }
  kept_.emplace_back(bytes, bytes + length);
  arrived_.notify();
}

base::Task UsbController::readEvents() {
  auto alive = alive_;
  int failures = 0;
  while (*alive && !failed_) {
    // A packet at a time, as the endpoint sends them: an event longer than a packet arrives in
    // several, and asking for more could join one event's last packet to the next event.
    auto got = co_await transfer(eventsIn_, kEventOffset, eventPacket_, false);
    if (!*alive) {
      co_return;
    }
    if (got.ok()) {
      if (failures) {
        base::logInfo("%s: events arrive again.", name_.c_str());
      }
      failures = 0;
      events_.take(memory_ + kEventOffset, got.transferred,
                   [this](const uint8_t *bytes, size_t length) { deliverEvent(bytes, length); });
      continue;
    }
    if (lost(got.status)) {
      fail("the controller is gone");
      co_return;
    }
    if (++failures == kReadFailures) {
      fail("its event endpoint keeps failing");
      co_return;
    }

    // The packet that failed may have been part of an event, whose rest would otherwise be read as
    // the start of the next.
    events_.clear();
    base::logWarning("%s: reading events failed with %ld.", name_.c_str(),
                     static_cast<long>(got.status));
    if (got.status == SystemCallError::kNotReady) {
      (void)co_await clearHalt(eventsIn_);
    }
  }
}

base::Task UsbController::readBulk() {
  auto alive = alive_;
  int failures = 0;
  while (*alive && !failed_) {
    // Patient, since the controller sends ACL data only when a peer does.
    auto got = co_await transfer(bulkIn_, kBulkInOffset, kBulkInSize, true);
    if (!*alive) {
      co_return;
    }
    if (got.ok()) {
      failures = 0;
      const auto *bytes = memory_ + kBulkInOffset;
      if (bulkCarriesEvents_) {
        bulkEvents_.take(bytes, got.transferred, [this](const uint8_t *event, size_t length) {
          deliverEvent(event, length);
        });
      } else {
        aclIn_.take(bytes, got.transferred, [this](const uint8_t *packet, size_t length) {
          if (running_ && acl_) {
            acl_(pw::span<const std::byte>(reinterpret_cast<const std::byte *>(packet), length));
          }
        });
      }
      continue;
    }
    if (lost(got.status)) {
      fail("the controller is gone");
      co_return;
    }
    if (++failures == kReadFailures) {
      fail("its bulk endpoint keeps failing");
      co_return;
    }
    base::logWarning("%s: reading ACL data failed with %ld.", name_.c_str(),
                     static_cast<long>(got.status));
    if (got.status == SystemCallError::kNotReady) {
      (void)co_await clearHalt(bulkIn_);
    }
  }
}

base::Task UsbController::writeCommands() {
  auto alive = alive_;
  while (*alive && !failed_) {
    if (commands_.empty()) {
      co_await queued_;
      continue;
    }
    auto packet = std::move(commands_.front());
    commands_.pop_front();
    std::memcpy(memory_ + kCommandOffset, packet.data(), packet.size());
    auto sent = co_await control(kCommandOffset, packet.size());
    if (!*alive) {
      co_return;
    }
    if (!sent.ok()) {
      if (lost(sent.status)) {
        fail("the controller is gone");
        co_return;
      }
      // Sapphire times the command out, as it would one the controller ignored.
      base::logWarning("%s refused command %02x%02x: %ld.", name_.c_str(), packet[1], packet[0],
                       static_cast<long>(sent.status));
    }
  }
}

base::Task UsbController::writeAcl() {
  auto alive = alive_;
  while (*alive && !failed_) {
    if (outgoing_.empty()) {
      co_await queued_;
      continue;
    }
    auto packet = std::move(outgoing_.front());
    outgoing_.pop_front();
    std::memcpy(memory_ + kAclOutOffset, packet.data(), packet.size());
    auto sent = co_await transfer(bulkOut_, kAclOutOffset, packet.size(), false);
    if (!*alive) {
      co_return;
    }
    if (!sent.ok()) {
      if (lost(sent.status)) {
        fail("the controller is gone");
        co_return;
      }
      base::logWarning("%s did not take ACL data: %ld.", name_.c_str(),
                       static_cast<long>(sent.status));
    }
  }
}

base::Async<bool> UsbController::command(std::vector<uint8_t> packet) {
  if (failed_ || packet.empty() || (packet.size() > kLongestPacket)) {
    co_return false;
  }
  std::memcpy(memory_ + kLoaderOffset, packet.data(), packet.size());
  co_return (co_await control(kLoaderOffset, packet.size())).ok();
}

base::Async<bool> UsbController::bulkCommand(std::vector<uint8_t> packet) {
  if (failed_ || packet.empty() || (packet.size() > kLongestPacket)) {
    co_return false;
  }
  std::memcpy(memory_ + kLoaderOffset, packet.data(), packet.size());
  co_return (co_await transfer(bulkOut_, kLoaderOffset, packet.size(), false)).ok();
}

base::Async<std::optional<std::vector<uint8_t>>>
UsbController::event(std::chrono::milliseconds limit) {
  auto expired = std::make_shared<bool>(false);
  if (kept_.empty() && !failed_) {
    executor_.spawn([](base::Executor &executor, base::Waiters &arrived,
                       std::shared_ptr<bool> expired, std::shared_ptr<bool> alive,
                       std::chrono::milliseconds limit) -> base::Task {
      auto timer = base::Timer::create();
      timer.setAfter(limit);
      (void)co_await base::Awaitable(executor, timer.handle());
      *expired = true;
      if (*alive) {
        arrived.notify();
      }
    }(executor_, arrived_, expired, alive_, limit));
  }
  while (kept_.empty() && !failed_ && !*expired) {
    co_await arrived_;
  }
  if (kept_.empty()) {
    co_return std::nullopt;
  }
  auto front = std::move(kept_.front());
  kept_.pop_front();
  co_return front;
}

void UsbController::countLinks(const uint8_t *bytes, size_t length) {
  if (links_.take(bytes, length)) {
    updateSuspend();
  }
}

void UsbController::setSuspendConnected(bool allowed) {
  suspendConnected_ = allowed;
  updateSuspend();
}

void UsbController::updateSuspend() {
  suspendWanted_ = suspendConnected_ || links_.empty();
  if (!telling_ && usb_ && (suspendTold_ != suspendWanted_)) {
    telling_ = true;
    executor_.spawn(tellSuspend());
  }
}

// Tells Xhci whether it may suspend the controller, one call at a time, until it has been told what
// is wanted now. Allowed, it suspends the controller once nothing has crossed the bus for a while,
// its reads left waiting, and the controller wakes the bus when it has an event or ACL data for
// them; a command or ACL data to send resumes it first. Refused, the controller keeps running.
base::Task UsbController::tellSuspend() {
  auto alive = alive_;
  while (*alive && !failed_ && (suspendTold_ != suspendWanted_)) {
    auto wanted = suspendWanted_;
    auto request = usb_->allowSuspendRequest();
    request.setAllowed(wanted);
    auto answer = co_await request.send();
    if (!*alive) {
      co_return;
    }
    if (!answer.ok()) {
      base::logWarning("%s: Xhci would not %s the controller being suspended: %ld.", name_.c_str(),
                       wanted ? "allow" : "stop", static_cast<long>(answer.status()));
    }
    suspendTold_ = wanted;
    base::logDebug("%s: %zu connection(s), so the controller %s be suspended while idle.",
                   name_.c_str(), links_.size(), wanted ? "may" : "may not");
  }
  telling_ = false;
}

void UsbController::setBulkEvents(bool events) {
  if (bulkCarriesEvents_ != events) {
    bulkCarriesEvents_ = events;
    bulkEvents_.clear();
    aclIn_.clear();
  }
}

void UsbController::Initialize(pw::Callback<void(pw::Status)> complete,
                               pw::Callback<void(pw::Status)> error) {
  if (failed_) {
    complete(pw::Status::Unavailable());
    return;
  }
  error_ = std::move(error);
  kept_.clear();
  running_ = true;
  complete(pw::OkStatus());
}

// The transport closing goes away after this, so nothing it gave is called again.
void UsbController::Close(pw::Callback<void(pw::Status)> callback) {
  running_ = false;
  event_ = nullptr;
  acl_ = nullptr;
  sco_ = nullptr;
  iso_ = nullptr;
  error_ = nullptr;
  // Partial packets from before, which a reset of the controller would never finish, and the
  // connections it ends.
  links_.clear();
  updateSuspend();
  events_.clear();
  bulkEvents_.clear();
  aclIn_.clear();
  commands_.clear();
  outgoing_.clear();
  voice_.set({}, nullptr);
  callback(pw::OkStatus());
}

void UsbController::SendCommand(pw::span<const std::byte> command) {
  if (!running_ || failed_ || command.empty() || (command.size() > kLongestPacket)) {
    return;
  }
  const auto *bytes = reinterpret_cast<const uint8_t *>(command.data());
  commands_.emplace_back(bytes, bytes + command.size());
  queued_.notify();
}

void UsbController::SendAclData(pw::span<const std::byte> data) {
  if (!running_ || failed_ || data.empty() || (data.size() > kLongestPacket)) {
    return;
  }
  const auto *bytes = reinterpret_cast<const uint8_t *>(data.data());
  outgoing_.emplace_back(bytes, bytes + data.size());
  queued_.notify();
}

void UsbController::SendScoData(pw::span<const std::byte> data) {
  if (running_ && !failed_) {
    voice_.send({reinterpret_cast<const uint8_t *>(data.data()), data.size()});
  }
}

// Every eight bytes a link carries need a ninth for the header of the packets they are in. A link
// mSBC crosses brings its packets of 60 bytes whole in a setting with room for one and its header,
// which the USB transport asks for and not every controller has.
void UsbController::ConfigureSco(ScoCodingFormat format, ScoEncoding encoding, ScoSampleRate rate,
                                 pw::Callback<void(pw::Status)> callback) {
  UsbVoice::Wanted wanted;
  wanted.handle = links_.voice().value_or(0);
  if (format == ScoCodingFormat::kMsbc) {
    wanted.bytes = 9;
    wanted.whole = 63;
  } else {
    wanted.bytes = static_cast<uint16_t>(
        (rate == ScoSampleRate::k16Khz ? 16 : 8) * (encoding == ScoEncoding::k16Bits ? 2 : 1) + 1);
  }
  auto shared = std::make_shared<pw::Callback<void(pw::Status)>>(std::move(callback));
  voice_.set(wanted,
             [shared](bool good) { (*shared)(good ? pw::OkStatus() : pw::Status::Unavailable()); });
}

void UsbController::ResetSco(pw::Callback<void(pw::Status)> callback) {
  auto shared = std::make_shared<pw::Callback<void(pw::Status)>>(std::move(callback));
  voice_.set({}, [shared](bool) { (*shared)(pw::OkStatus()); });
}

void UsbController::GetFeatures(pw::Callback<void(FeaturesBits)> callback) {
  callback(voice_.available() ? FeaturesBits::kHciSco : FeaturesBits{0});
}

void UsbController::EncodeVendorCommand(
    pw::bluetooth::VendorCommandParameters,
    pw::Callback<void(pw::Result<pw::span<const std::byte>>)> callback) {
  callback(pw::Status::Unimplemented());
}
} // namespace desktop::bluetooth
