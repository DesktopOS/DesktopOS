/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   USB HID interfaces
 *   Desktop Drivers
 **********************************************************/
#include "interface.h"

#include <algorithm>
#include <base/log.h>
#include <string>
#include <text/utf8.h>

namespace desktop::usb_hid {
namespace {
constexpr size_t kPageSize = 0x1000;

// The buffer transfers copy through, split so control requests, input reports and output reports
// never share it.
constexpr size_t kControlOffset = 0;
constexpr size_t kControlSize = 4 * kPageSize;
constexpr size_t kReportOffset = kControlSize;
constexpr size_t kReportSize = kPageSize;
constexpr size_t kOutputOffset = kReportOffset + kReportSize;
constexpr size_t kOutputSize = kPageSize;
constexpr size_t kBufferExtent = kOutputOffset + kOutputSize;

constexpr uint8_t kInterfaceClassHid = 3;
constexpr uint8_t kSubclassBoot = 1;
constexpr unsigned kTransferInterrupt = 3;

constexpr uint8_t kRequestGetDescriptor = 6;
constexpr uint8_t kRequestGetReport = 0x01;
constexpr uint8_t kRequestSetReport = 0x09;
constexpr uint8_t kRequestSetIdle = 0x0a;
constexpr uint8_t kRequestSetProtocol = 0x0b;

// Get_Report's and Set_Report's report types, in the high byte of the request's value.
constexpr uint16_t kReportOutput = 2;
constexpr uint16_t kReportFeature = 3;

constexpr uint8_t kDescriptorDevice = 1;
constexpr uint8_t kDescriptorString = 3;
constexpr uint8_t kDescriptorHid = 0x21;
constexpr uint8_t kDescriptorReport = 0x22;

constexpr uint16_t kProtocolReport = 1;

// The device descriptor's length, and where in it the manufacturer's and product's string indexes
// are.
constexpr size_t kDeviceDescriptorLength = 18;
constexpr size_t kManufacturerIndexAt = 14;
constexpr size_t kProductIndexAt = 15;
constexpr size_t kSerialIndexAt = 16;

// The language asked for when the device lists none: US English.
constexpr uint16_t kEnglish = 0x0409;

// Trims spaces, which some devices pad their strings with.
std::string trimmed(std::string text) {
  auto first = text.find_first_not_of(' ');
  if (first == std::string::npos) {
    return {};
  }
  return text.substr(first, text.find_last_not_of(' ') - first + 1);
}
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

  if (length) {
    message.handles.buffer = buffer_.duplicate();
  }

  auto response = co_await message.send();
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
  message.handles.buffer = buffer_.duplicate();

  auto response = co_await message.send();
  if (!response.ok()) {
    // A canceled transfer means the device is gone: the controller ends pending transfers for a
    // detached device. A closed channel means the controller is.
    auto status = response.status();
    if ((status == SystemCallError::kCanceled) || (status == SystemCallError::kNotFound) ||
        (status == SystemCallError::kPeerClosed)) {
      online_ = false;
    }
    co_return Io{status, 0};
  }
  co_return Io{SystemCallError::kSuccess, response.results().getTransferred(),
               response.results().getTime()};
}

base::Async<bool> Interface::clearHalt(uint8_t endpoint) {
  auto message = usb_->clearHaltRequest();
  message.setEndpoint(endpoint);
  auto response = co_await message.send();
  co_return response.ok();
}

// The interface does not give its report descriptor's length; its HID descriptor does, a class
// descriptor among those that follow the interface's in the configuration, which Xhci passes on.
size_t Interface::reportDescriptorLength(const uint8_t *bytes, size_t size) {
  for (size_t at = 0; at + 2 <= size;) {
    auto length = static_cast<size_t>(bytes[at]);
    if ((length < 2) || (at + length > size)) {
      break;
    }

    if ((bytes[at + 1] == kDescriptorHid) && (length >= 9)) {
      auto described = static_cast<size_t>(bytes[at + 5]);
      for (size_t i = 0; (i < described) && (6 + i * 3 + 2 < length); ++i) {
        if (bytes[at + 6 + i * 3] == kDescriptorReport) {
          return static_cast<size_t>(bytes[at + 7 + i * 3] |
                                     (uint16_t{bytes[at + 8 + i * 3]} << 8));
        }
      }
    }

    at += length;
  }

  return 0;
}

base::Async<bool> Interface::readReportDescriptor(size_t length) {
  auto wanted = std::min(length, kControlSize);
  auto got = co_await control(0x81, kRequestGetDescriptor, kDescriptorReport << 8, number_,
                              kControlOffset, wanted);
  if (!got.ok() || !got.transferred) {
    co_return false;
  }
  descriptor_.assign(memory_ + kControlOffset, memory_ + kControlOffset + got.transferred);
  co_return reports_.parse(descriptor_.data(), descriptor_.size());
}

base::Async<std::optional<std::vector<uint8_t>>> Interface::getFeature(uint8_t id) {
  auto length = reports_.featureLength(id);
  if (!length) {
    co_return std::nullopt;
  }

  // The device sends the report as it would an input report, so with its ID first where the
  // descriptor declares IDs.
  auto identified = reports_.identified() ? 1u : 0u;
  auto held = co_await control_.lock();
  auto got = co_await control(0xa1, kRequestGetReport, (kReportFeature << 8) | id, number_,
                              kControlOffset, std::min(length + identified, kControlSize));
  if (!got.ok() || (got.transferred < identified)) {
    co_return std::nullopt;
  }
  const auto *bytes = memory_ + kControlOffset;
  co_return std::vector<uint8_t>(bytes + identified, bytes + got.transferred);
}

base::Async<bool> Interface::setFeature(uint8_t id, const std::vector<uint8_t> &body) {
  co_return co_await setReport(kReportFeature, id, body);
}

// An interface with an interrupt OUT endpoint takes its output reports there, and one without takes
// them through Set_Report (HID 1.11, 4.4). A device with the endpoint may refuse Set_Report: QMK's
// keyboards, Keychron's among them, stall it on the interface their configuration tools use.
base::Async<bool> Interface::setOutput(uint8_t id, const std::vector<uint8_t> &body) {
  if (!outputEndpoint_) {
    co_return co_await setReport(kReportOutput, id, body);
  }

  auto identified = reports_.identified() ? 1u : 0u;
  auto length = body.size() + identified;
  if (!length || (length > kOutputSize)) {
    co_return false;
  }

  auto held = co_await output_.lock();
  auto *bytes = memory_ + kOutputOffset;
  if (identified) {
    bytes[0] = id;
  }
  std::copy(body.begin(), body.end(), bytes + identified);
  auto put = co_await transfer(outputEndpoint_, kOutputOffset, length);
  if (put.status == SystemCallError::kNotReady) {
    // The device stalled the report, and takes the next once the halt is cleared.
    (void)co_await clearHalt(outputEndpoint_);
  }
  co_return put.ok();
}

base::Async<bool> Interface::setReport(uint16_t type, uint8_t id,
                                       const std::vector<uint8_t> &body) {
  auto identified = reports_.identified() ? 1u : 0u;
  if (body.size() + identified > kControlSize) {
    co_return false;
  }

  auto held = co_await control_.lock();
  auto *bytes = memory_ + kControlOffset;
  if (identified) {
    bytes[0] = id;
  }
  std::copy(body.begin(), body.end(), bytes + identified);
  auto put = co_await control(0x21, kRequestSetReport, static_cast<uint16_t>((type << 8) | id),
                              number_, kControlOffset, body.size() + identified);
  co_return put.ok();
}

base::Async<bool> Interface::open(std::string name, base::Channel transport) {
  name_ = std::move(name);
  if (!transport.valid()) {
    co_return false;
  }

  transport_ = std::make_unique<base::rpc::Client>(executor_, std::move(transport),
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
  release_ = interface.getDeviceRelease();
  number_ = interface.getInterfaceNumber();
  subclass_ = interface.getInterfaceSubclass();
  protocol_ = interface.getInterfaceProtocol();
  auto classDescriptors = interface.getDescriptors();
  auto described = reportDescriptorLength(classDescriptors.begin(), classDescriptors.size());

  for (auto endpoint : interface.getEndpoints()) {
    if ((endpoint.getAttributes() & 3) != kTransferInterrupt) {
      continue;
    }
    if (!(endpoint.getAddress() & 0x80)) {
      if (!outputEndpoint_) {
        outputEndpoint_ = endpoint.getAddress();
      }
    } else if (!endpoint_) {
      endpoint_ = endpoint.getAddress();
      packet_ = endpoint.getMaxPacketSize();
    }
  }

  // A HID interface without an interrupt IN endpoint cannot be read: reports arrive on an interrupt
  // endpoint, and the control endpoint's Get_Report returns current state rather than waiting for
  // changes.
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

  if (!described || !(co_await readReportDescriptor(described))) {
    base::logWarning("%s gave no report descriptor this driver can read.", name_.c_str());
    co_return false;
  }

  (void)co_await readStrings();
  co_return co_await configure();
}

// The name is as Linux names a HID device: the product string, after the manufacturer's unless the
// product already starts with it. Each descriptor is read at its exact length, its header first,
// rather than by asking for more than it holds.
base::Async<bool> Interface::readStrings() {
  auto *bytes = memory_ + kControlOffset;
  auto device = co_await control(0x80, kRequestGetDescriptor, kDescriptorDevice << 8, 0,
                                 kControlOffset, kDeviceDescriptorLength);
  if (!device.ok() || (device.transferred < kDeviceDescriptorLength)) {
    co_return false;
  }
  auto manufacturerIndex = bytes[kManufacturerIndexAt];
  auto productIndex = bytes[kProductIndexAt];
  auto serialIndex = bytes[kSerialIndexAt];
  if (!manufacturerIndex && !productIndex && !serialIndex) {
    co_return true;
  }

  // String zero lists the languages the others come in; the first is asked for.
  auto language = kEnglish;
  auto languages =
      co_await control(0x80, kRequestGetDescriptor, kDescriptorString << 8, 0, kControlOffset, 4);
  if (languages.ok() && (languages.transferred == 4) && (bytes[0] >= 4) &&
      (bytes[1] == kDescriptorString)) {
    language = static_cast<uint16_t>(bytes[2] | (uint16_t{bytes[3]} << 8));
  }

  auto manufacturer = co_await readString(manufacturerIndex, language);
  auto product = co_await readString(productIndex, language);
  serial_ = co_await readString(serialIndex, language);
  if (product.empty() || manufacturer.empty() || product.starts_with(manufacturer)) {
    productName_ = product.empty() ? manufacturer : product;
  } else {
    productName_ = manufacturer + " " + product;
  }
  co_return true;
}

base::Async<std::string> Interface::readString(uint8_t index, uint16_t language) {
  if (!index) {
    co_return std::string();
  }
  auto *bytes = memory_ + kControlOffset;
  auto value = static_cast<uint16_t>((kDescriptorString << 8) | index);
  auto header = co_await control(0x80, kRequestGetDescriptor, value, language, kControlOffset, 2);
  if (!header.ok() || (header.transferred < 2) || (bytes[1] != kDescriptorString) ||
      (bytes[0] < 4)) {
    co_return std::string();
  }
  size_t length = bytes[0];
  auto whole =
      co_await control(0x80, kRequestGetDescriptor, value, language, kControlOffset, length);
  if (!whole.ok() || (whole.transferred < length)) {
    co_return std::string();
  }

  // UTF-16, little-endian, after the two-byte header.
  std::string text;
  for (size_t at = 2; at + 1 < length; at += 2) {
    char32_t unit = bytes[at] | (char32_t{bytes[at + 1]} << 8);
    if ((unit >= 0xd800) && (unit < 0xdc00) && (at + 3 < length)) {
      char32_t low = bytes[at + 2] | (char32_t{bytes[at + 3]} << 8);
      if ((low >= 0xdc00) && (low < 0xe000)) {
        unit = 0x10000 + ((unit - 0xd800) << 10) + (low - 0xdc00);
        at += 2;
      }
    }
    if (unit) {
      text::append(text, unit);
    }
  }
  co_return trimmed(std::move(text));
}

base::Async<bool> Interface::configure() {
  auto held = co_await control_.lock();

  // Report protocol, since the report descriptor read at open describes it. A boot-capable
  // interface may have been left in boot protocol by earlier software, and a device in the wrong
  // protocol sends an unexpected layout.
  if (subclass_ == kSubclassBoot) {
    (void)co_await control(0x21, kRequestSetProtocol, kProtocolReport, number_, 0, 0);
  }

  // Report only on change, rather than repeating the same report at the endpoint's interval.
  // Devices without Set_Idle stall it, so the result is not checked; those devices report on change
  // by default.
  (void)co_await control(0x21, kRequestSetIdle, 0, number_, 0, 0);
  co_return true;
}

base::Async<bool> Interface::resume() {
  if (!online_) {
    co_return true;
  }

  (void)co_await configure();
  co_return online_;
}

base::Async<size_t> Interface::read() {
  auto wanted = std::min<size_t>(packet_, kReportSize);
  auto got = co_await transfer(endpoint_, kReportOffset, wanted);
  if (got.status == SystemCallError::kNotReady) {
    // The endpoint halted. Clearing it lets the device send again; a device that halts again
    // immediately leaves the caller waiting, and the keyboard unusable.
    (void)co_await clearHalt(endpoint_);
    co_return 0;
  }
  if (!got.ok() || !got.transferred) {
    co_return 0;
  }
  arrived_ = got.arrived;
  co_return got.transferred;
}

const uint8_t *Interface::data() const { return memory_ + kReportOffset; }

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
