/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   USB HID interfaces
 *   Desktop Drivers
 **********************************************************/
#include "interface.h"

#include <algorithm>
#include <base/log.h>

namespace desktop::usb_hid {
namespace {
constexpr size_t kPageSize = 0x1000;

// The buffer transfers copy through, split so that a control request and a report never share it.
constexpr size_t kControlOffset = 0;
constexpr size_t kControlSize = 4 * kPageSize;
constexpr size_t kReportOffset = kControlSize;
constexpr size_t kReportSize = kPageSize;
constexpr size_t kBufferExtent = kReportOffset + kReportSize;

constexpr uint8_t kInterfaceClassHid = 3;
constexpr uint8_t kSubclassBoot = 1;
constexpr unsigned kTransferInterrupt = 3;

constexpr uint8_t kRequestGetDescriptor = 6;
constexpr uint8_t kRequestSetIdle = 0x0a;
constexpr uint8_t kRequestSetProtocol = 0x0b;

constexpr uint8_t kDescriptorConfiguration = 2;
constexpr uint8_t kDescriptorInterface = 4;
constexpr uint8_t kDescriptorHid = 0x21;
constexpr uint8_t kDescriptorReport = 0x22;

constexpr uint16_t kProtocolReport = 1;
} // namespace

base::Async<Interface::Io> Interface::control(uint8_t requestType, uint8_t request, uint16_t value,
                                              uint16_t index, size_t offset, size_t length) {
  if (!online_) {
    co_return Io{SystemCallError::kCanceled, 0};
  }

  auto message = usb_->controlRequest();
  message.setRequestType(requestType);
  message.setRequest(request);
  message.setValue(value);
  message.setIndex(index);
  message.setOffset(offset);
  message.setLength(static_cast<uint32_t>(length));

  std::unique_ptr<base::Pageset> copy;
  if (length) {
    copy = std::make_unique<base::Pageset>(buffer_.duplicate(PagesetRights::kAll));
    message.handles.buffer = copy->handle();
  }

  auto response = co_await message.send();
  if (copy) {
    copy->release();
  }
  if (!response.ok()) {
    co_return Io{response.status(), 0};
  }
  co_return Io{SystemCallError::kSuccess, response.results().getTransferred()};
}

base::Async<Interface::Io> Interface::transfer(uint8_t endpoint, size_t offset, size_t length) {
  if (!online_) {
    co_return Io{SystemCallError::kCanceled, 0};
  }

  auto message = usb_->transferRequest();
  message.setEndpoint(endpoint);
  message.setOffset(offset);
  message.setLength(static_cast<uint32_t>(length));
  auto copy = buffer_.duplicate(PagesetRights::kAll);
  message.handles.buffer = copy.handle();

  auto response = co_await message.send();
  copy.release();
  if (!response.ok()) {
    // A canceled transfer is the device saying it has gone: the controller ends what was pending
    // on a device it no longer has, and nothing this driver does will bring it back.
    auto status = response.status();
    if ((status == SystemCallError::kCanceled) || (status == SystemCallError::kNotFound)) {
      online_ = false;
    }
    co_return Io{status, 0};
  }
  co_return Io{SystemCallError::kSuccess, response.results().getTransferred()};
}

base::Async<bool> Interface::clearHalt() {
  auto message = usb_->clearHaltRequest();
  message.setEndpoint(endpoint_);
  auto response = co_await message.send();
  co_return response.ok();
}

base::Async<size_t> Interface::reportDescriptorLength() {
  // The interface itself does not say how long its report descriptor is: the HID descriptor does,
  // and that is a class descriptor inside the configuration, which is not among what the xHCI
  // driver publishes. So the configuration is read again here, and walked to this interface.
  auto header = co_await control(0x80, kRequestGetDescriptor, kDescriptorConfiguration << 8, 0,
                                 kControlOffset, 4);
  if (!header.ok() || (header.transferred < 4)) {
    co_return 0;
  }

  auto *bytes = memory_ + kControlOffset;
  auto total = static_cast<size_t>(bytes[2] | (uint16_t{bytes[3]} << 8));
  if ((total < 4) || (total > kControlSize)) {
    co_return 0;
  }

  auto whole = co_await control(0x80, kRequestGetDescriptor, kDescriptorConfiguration << 8, 0,
                                kControlOffset, total);
  if (!whole.ok() || (whole.transferred < total)) {
    co_return 0;
  }

  bool inside = false;
  for (size_t at = 0; at + 2 <= total;) {
    auto length = static_cast<size_t>(bytes[at]);
    auto type = bytes[at + 1];
    if ((length < 2) || (at + length > total)) {
      break;
    }

    if ((type == kDescriptorInterface) && (length >= 9)) {
      inside = (bytes[at + 2] == number_) && (bytes[at + 3] == 0);
    } else if (inside && (type == kDescriptorHid) && (length >= 9)) {
      auto described = static_cast<size_t>(bytes[at + 5]);
      for (size_t i = 0; (i < described) && (6 + i * 3 + 2 < length); ++i) {
        if (bytes[at + 6 + i * 3] == kDescriptorReport) {
          co_return static_cast<size_t>(bytes[at + 7 + i * 3] |
                                        (uint16_t{bytes[at + 8 + i * 3]} << 8));
        }
      }
    }

    at += length;
  }

  co_return 0;
}

base::Async<bool> Interface::readReportDescriptor(size_t length) {
  auto wanted = std::min(length, kControlSize);
  auto got = co_await control(0x81, kRequestGetDescriptor, kDescriptorReport << 8, number_,
                              kControlOffset, wanted);
  if (!got.ok() || !got.transferred) {
    co_return false;
  }
  co_return reports_.parse(memory_ + kControlOffset, got.transferred);
}

base::Async<bool> Interface::open(std::string name, ChannelHandle transport) {
  name_ = std::move(name);
  channel_ = base::Channel(base::ChannelRef(transport));
  if (!channel_.valid()) {
    co_return false;
  }

  transport_ = std::make_unique<base::rpc::Client>(executor_, channel_.handle(),
                                                   rpc::UsbDevice::kInterfaceId);
  usb_ = std::make_unique<rpc::UsbDevice::Client>(*transport_);
  transport_->start();
  online_ = true;

  auto information = co_await usb_->infoRequest().send();
  if (!information.ok()) {
    co_return false;
  }

  auto interface = information.results().getInterface();
  if (interface.getInterfaceClass() != kInterfaceClassHid) {
    co_return false;
  }
  vendor_ = interface.getDeviceVendor();
  product_ = interface.getDeviceProduct();
  number_ = interface.getInterfaceNumber();
  subclass_ = interface.getInterfaceSubclass();

  for (auto endpoint : interface.getEndpoints()) {
    if (((endpoint.getAttributes() & 3) == kTransferInterrupt) && (endpoint.getAddress() & 0x80)) {
      endpoint_ = endpoint.getAddress();
      packet_ = endpoint.getMaxPacketSize();
      break;
    }
  }

  // A HID interface with nothing to report on is one there is no way to read: reports arrive on an
  // interrupt endpoint, and the control endpoint's Get_Report is for the state of a device rather
  // than for waiting on it.
  if (!endpoint_ || !packet_) {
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

  auto described = co_await reportDescriptorLength();
  if (!described || !(co_await readReportDescriptor(described))) {
    base::logWarning("%s says nothing this driver can read reports by.", name_.c_str());
    co_return false;
  }

  // Report protocol, because the report descriptor just read is what describes it. A boot capable
  // interface may have been left in boot protocol by whatever ran before this system, and a device
  // in the wrong protocol answers with a layout nothing here expects.
  if (subclass_ == kSubclassBoot) {
    (void)co_await control(0x21, kRequestSetProtocol, kProtocolReport, number_, 0, 0);
  }

  // Only when something changes, rather than the same report over and over at whatever rate the
  // endpoint's interval sets. Devices that do not implement Set_Idle stall it, which is why the
  // answer is not checked: the default for those is to report on change anyway.
  (void)co_await control(0x21, kRequestSetIdle, 0, number_, 0, 0);
  co_return true;
}

base::Async<size_t> Interface::read() {
  auto wanted = std::min<size_t>(packet_, kReportSize);
  auto got = co_await transfer(endpoint_, kReportOffset, wanted);
  if (got.status == SystemCallError::kNotReady) {
    // The endpoint halted. Clearing it is what lets the device speak again; a device that halts it
    // straight back leaves the caller waiting, which is what a keyboard nobody can type on is.
    (void)co_await clearHalt();
    co_return 0;
  }
  if (!got.ok() || !got.transferred) {
    co_return 0;
  }

  // Where the descriptor declares report ids, the first byte is the id and the body follows it.
  auto identified = reports_.identified() ? 1u : 0u;
  identifier_ = identified ? memory_[kReportOffset] : 0;
  co_return got.transferred - identified;
}

const uint8_t *Interface::report() const {
  return memory_ + kReportOffset + (reports_.identified() ? 1 : 0);
}

void Interface::detach() {
  if (!online_) {
    return;
  }
  online_ = false;
  if (transport_) {
    transport_->stop();
  }
}
} // namespace desktop::usb_hid
