/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   USB HID interfaces
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../hid/report.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/rpc/client.h>
#include <base/vmar.h>
#include <cstdint>
#include <memory>
#include <string>
#include <usb.capnp.h>
#include <usb.rpc.h>

namespace desktop::usb_hid {
// The report descriptor parser is shared with the other HID transports; see drivers/hid/report.h.
using namespace desktop::hid;

// The keyboard and pointer drivers share everything except report interpretation: each takes one
// HID interface from the Device Manager, reads its report descriptor, then reads reports from its
// interrupt endpoint until the device goes away.
class Interface {
public:
  explicit Interface(base::Executor &executor) : executor_(executor) {}

  // Takes what the Device Manager provided: opens the transport, checks for a HID interface with an
  // interrupt IN endpoint, reads and parses its report descriptor, and asks the device to report
  // only on change. False for a device this driver cannot drive, which is a decline rather than a
  // failure.
  base::Async<bool> open(std::string name, base::Channel transport);

  // One report, however many bytes arrived; zero once the device is gone. Pending while the device
  // has nothing to report.
  base::Async<size_t> read();

  // When the interrupt that brought the last report arrived, or zero; see usb.capnp.
  uint64_t arrived() const { return arrived_; }

  // The report body the last read returned; the report ID, where the descriptor declares IDs, is
  // `identifier`.
  const uint8_t *report() const;
  uint8_t identifier() const { return identifier_; }

  const std::string &name() const { return name_; }
  const ReportMap &reports() const { return reports_; }
  uint16_t vendor() const { return vendor_; }
  uint16_t product() const { return product_; }
  bool online() const { return online_; }

  // The device is gone, or this driver is being detached. Ends a pending read.
  void detach();

  // Sets the protocol and idle rate again, after waking from suspend left the device as it is at
  // power-on. The controller addressed and configured it again, and kept the pending read.
  base::Async<bool> resume();

private:
  struct Io {
    SystemCallError status = SystemCallError::kUnexpected;
    uint32_t transferred = 0;
    uint64_t arrived = 0;
    bool ok() const { return status == SystemCallError::kSuccess; }
  };

  base::Async<Io> control(uint8_t requestType, uint8_t request, uint16_t value, uint16_t index,
                          size_t offset, size_t length);
  base::Async<Io> transfer(uint8_t endpoint, size_t offset, size_t length);
  base::Async<bool> clearHalt();

  // The length of this interface's report descriptor, from the configuration descriptor. Zero if
  // the interface has no HID descriptor naming one.
  base::Async<size_t> reportDescriptorLength();
  base::Async<bool> readReportDescriptor(size_t length);

  // Report protocol and report-on-change, which open asks for and a device forgets with its power.
  base::Async<bool> configure();

  base::Executor &executor_;
  std::string name_;
  bool online_ = false;

  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::UsbDevice::Client> usb_;

  base::Pageset buffer_;
  base::Vmar mapping_;
  uint8_t *memory_ = nullptr;

  uint16_t vendor_ = 0;
  uint16_t product_ = 0;
  uint8_t number_ = 0;
  uint8_t subclass_ = 0;
  uint8_t endpoint_ = 0;
  uint16_t packet_ = 0;
  uint8_t identifier_ = 0;
  uint64_t arrived_ = 0;
  ReportMap reports_;
};
} // namespace desktop::usb_hid
