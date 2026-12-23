/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A USB interface, as its class driver calls it
 *   Desktop Drivers
 **********************************************************/
#include "client.h"

#include <text/utf8.h>
#include <utility>

namespace desktop::usb {
namespace {
constexpr size_t kPageSize = 0x1000;
constexpr uint8_t kFromDevice = 0x80;
constexpr uint8_t kGetDescriptor = 6;
constexpr uint16_t kDescriptorDevice = 1 << 8;
constexpr uint16_t kDescriptorString = 3 << 8;
constexpr uint16_t kEnglish = 0x0409;

// The device descriptor's length, and where in it the product string's index is (USB 2.0, 9.6.1).
constexpr size_t kDeviceDescriptorLength = 18;
constexpr size_t kProductIndexAt = 15;

// UTF-16, little-endian.
std::string utf8(const uint8_t *bytes, size_t length) {
  std::string text;
  for (size_t at = 0; at + 1 < length; at += 2) {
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
  auto first = text.find_first_not_of(' ');
  return (first == std::string::npos) ? std::string()
                                      : text.substr(first, text.find_last_not_of(' ') - first + 1);
}
} // namespace

void Staging::create(size_t bytes) {
  size = (bytes + kPageSize - 1) & ~(kPageSize - 1);
  pages = base::Pageset::create(size);
  pages.alloc(0, size);
  mapping = base::Vmar::reserve(kCurrentAddressSpace, size);
  memory = reinterpret_cast<uint8_t *>(mapping.map(pages, size, MemoryPermissions::kReadWrite,
                                                   MemoryCache::kWriteBack, 0, mapping.start()));
}

void Usb::open(base::Channel channel) {
  transport_ = std::make_unique<base::rpc::Client>(executor_, std::move(channel),
                                                   rpc::UsbDevice::kInterfaceId);
  client_ = std::make_unique<rpc::UsbDevice::Client>(*transport_);
  transport_->start();
}

base::Async<Io> Usb::control(uint8_t requestType, uint8_t request, uint16_t value, uint16_t index,
                             Staging *buffer, size_t length) {
  auto message = client_->controlRequest();
  message.setRequestType(requestType);
  message.setRequest(request);
  message.setValue(value);
  message.setIndex(index);
  message.setOffset(0);
  message.setLength(static_cast<uint32_t>(length));
  if (length) {
    message.handles.buffer = buffer->pages.duplicate();
  }
  auto response = co_await message.send();
  if (!response.ok()) {
    co_return Io{response.status(), 0};
  }
  co_return Io{SystemCallError::kSuccess, response.results().getTransferred()};
}

base::Async<Io> Usb::transfer(uint8_t endpoint, Staging &buffer, size_t length, bool patient) {
  auto message = client_->transferRequest();
  message.setEndpoint(endpoint);
  message.setOffset(0);
  message.setLength(static_cast<uint32_t>(length));
  message.setPatient(patient);
  message.handles.buffer = buffer.pages.duplicate();
  auto response = co_await message.send();
  if (!response.ok()) {
    co_return Io{response.status(), 0};
  }
  co_return Io{SystemCallError::kSuccess, response.results().getTransferred()};
}

base::Async<bool> Usb::clearHalt(uint8_t endpoint) {
  auto message = client_->clearHaltRequest();
  message.setEndpoint(endpoint);
  co_return (co_await message.send()).ok();
}

base::Async<std::string> Usb::productName(Staging &buffer) {
  auto device = co_await control(kFromDevice, kGetDescriptor, kDescriptorDevice, 0, &buffer,
                                 kDeviceDescriptorLength);
  auto index = (device.ok() && (device.transferred == kDeviceDescriptorLength))
                   ? buffer.memory[kProductIndexAt]
                   : uint8_t{0};
  if (!index) {
    co_return std::string();
  }

  // String zero lists the languages the others come in. Each descriptor is read at its exact
  // length, its header first, since some devices answer a request for more than that badly.
  auto language = kEnglish;
  auto languages = co_await control(kFromDevice, kGetDescriptor, kDescriptorString, 0, &buffer, 4);
  if (languages.ok() && (languages.transferred == 4) && (buffer.memory[0] >= 4)) {
    language = static_cast<uint16_t>(buffer.memory[2] | (buffer.memory[3] << 8));
  }

  auto value = static_cast<uint16_t>(kDescriptorString | index);
  auto header = co_await control(kFromDevice, kGetDescriptor, value, language, &buffer, 2);
  size_t length = buffer.memory[0];
  if (!header.ok() || (header.transferred < 2) || (length < 4)) {
    co_return std::string();
  }
  auto whole = co_await control(kFromDevice, kGetDescriptor, value, language, &buffer, length);
  if (!whole.ok() || (whole.transferred < length)) {
    co_return std::string();
  }
  co_return utf8(buffer.memory + 2, length - 2);
}
} // namespace desktop::usb
