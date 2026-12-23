/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A USB interface, as its class driver calls it
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/rpc/client.h>
#include <base/system/systemcall.h>
#include <base/vmar.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <usb.capnp.h>
#include <usb.rpc.h>

namespace desktop::usb {

// Memory a transfer copies through, whole pages. Xhci maps it for the length of each call.
struct Staging {
  base::Pageset pages;
  base::Vmar mapping;
  uint8_t *memory = nullptr;
  size_t size = 0;

  // Throws if the memory cannot be had.
  void create(size_t bytes);
};

struct Io {
  SystemCallError status = SystemCallError::kSuccess;
  uint32_t transferred = 0;
  bool ok() const { return status == SystemCallError::kSuccess; }
};

// One interface's UsbDevice channel (usb.capnp).
class Usb {
public:
  explicit Usb(base::Executor &executor) : executor_(executor) {}

  void open(base::Channel channel);

  bool valid() const { return client_ != nullptr; }
  rpc::UsbDevice::Client &client() { return *client_; }

  base::Async<Io> control(uint8_t requestType, uint8_t request, uint16_t value, uint16_t index,
                          Staging *buffer, size_t length);
  base::Async<Io> transfer(uint8_t endpoint, Staging &buffer, size_t length, bool patient);
  base::Async<bool> clearHalt(uint8_t endpoint);

  // The product string of the device, in the first language it has, without the spaces some devices
  // pad it with; empty if it has none. Read through `buffer`, which holds at least 256 bytes.
  base::Async<std::string> productName(Staging &buffer);

private:
  base::Executor &executor_;
  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::UsbDevice::Client> client_;
};
} // namespace desktop::usb
