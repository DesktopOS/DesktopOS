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
#include <optional>
#include <string>
#include <usb.capnp.h>
#include <usb.rpc.h>
#include <vector>

namespace desktop::usb_hid {
// The report descriptor parser is shared with the other HID transports; see drivers/hid/report.h.
using namespace desktop::hid;

// One HID interface of a USB device: its report descriptor, the reports from its interrupt IN
// endpoint, its feature reports through the control endpoint, and its output reports through its
// interrupt OUT endpoint, or the control endpoint if it has none.
class Interface {
public:
  explicit Interface(base::Executor &executor)
      : executor_(executor), control_(executor), output_(executor) {}

  // Takes what the Device Manager provided: opens the transport, checks for a HID interface with an
  // interrupt IN endpoint, reads and parses its report descriptor, and asks the device to report
  // only on change. False for a device this driver cannot drive, which is a decline rather than a
  // failure.
  base::Async<bool> open(std::string name, base::Channel transport);

  // One report, starting with its ID where the descriptor declares IDs, however many bytes
  // arrived: its length, or zero once the device is gone. Pending while the device has nothing to
  // report. Only one read may be outstanding.
  base::Async<size_t> read();

  // The report the last read returned, and when the interrupt that brought it arrived, or zero;
  // see usb.capnp.
  const uint8_t *data() const;
  uint64_t arrived() const { return arrived_; }

  // A feature report's body, after its ID, through Get_Report. Nothing if the device refuses.
  base::Async<std::optional<std::vector<uint8_t>>> getFeature(uint8_t id);

  // Writes a feature report's body through Set_Report. False if the device refuses.
  base::Async<bool> setFeature(uint8_t id, const std::vector<uint8_t> &body);

  // Sends an output report's body, such as a keyboard's lights or a request to a vendor's
  // collection. False if the device refuses it, or does not take it within five seconds.
  base::Async<bool> setOutput(uint8_t id, const std::vector<uint8_t> &body);

  const std::string &name() const { return name_; }
  const std::vector<uint8_t> &descriptor() const { return descriptor_; }
  const ReportMap &reports() const { return reports_; }
  uint16_t vendor() const { return vendor_; }
  uint16_t product() const { return product_; }
  uint16_t release() const { return release_; }
  // The interface's subclass and protocol: 1 is the boot subclass, and its protocols 1 a keyboard
  // and 2 a mouse (HID 1.11, 4.2 and 4.3).
  uint8_t subclass() const { return subclass_; }
  uint8_t protocol() const { return protocol_; }
  // What the device calls itself and its serial number string, empty if it has none, for
  // HidDevice.describe; see readStrings.
  const std::string &productName() const { return productName_; }
  const std::string &serial() const { return serial_; }
  bool online() const { return online_; }

  // The device is gone, or this driver is being detached. Ends a pending read.
  void detach();

  // Sets the protocol and idle rate again, after waking from suspend left the device as it is at
  // power-on. The controller addressed and configured it again, and kept the pending read.
  base::Async<bool> resume();

private:
  // Set_Report of `type`, output or feature, with the ID first where the descriptor declares IDs.
  base::Async<bool> setReport(uint16_t type, uint8_t id, const std::vector<uint8_t> &body);

  struct Io {
    SystemCallError status = SystemCallError::kUnexpected;
    uint32_t transferred = 0;
    uint64_t arrived = 0;
    bool ok() const { return status == SystemCallError::kSuccess; }
  };

  base::Async<Io> control(uint8_t requestType, uint8_t request, uint16_t value, uint16_t index,
                          size_t offset, size_t length);
  base::Async<Io> transfer(uint8_t endpoint, size_t offset, size_t length);
  base::Async<bool> clearHalt(uint8_t endpoint);

  // The length of this interface's report descriptor, from its HID descriptor among `bytes`, the
  // class descriptors UsbInterface.descriptors gives. Zero if there is no HID descriptor naming
  // one.
  static size_t reportDescriptorLength(const uint8_t *bytes, size_t size);
  base::Async<bool> readReportDescriptor(size_t length);

  // Sets the name from the device's manufacturer and product strings joined, empty where it gives
  // neither, and its serial number. False if the device descriptor could not be read. readString
  // reads one string descriptor in `language`, empty if the device has none or refuses it.
  base::Async<bool> readStrings();
  base::Async<std::string> readString(uint8_t index, uint16_t language);

  // Report protocol and report-on-change, which open asks for and a device forgets with its power.
  base::Async<bool> configure();

  base::Executor &executor_;
  std::string name_;
  bool online_ = false;

  // Control requests share one region of the buffer, so they go one at a time, and so do output
  // reports sent to the interrupt OUT endpoint, which have a region of their own.
  base::AsyncMutex control_;
  base::AsyncMutex output_;

  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::UsbDevice::Client> usb_;

  base::Pageset buffer_;
  base::Vmar mapping_;
  uint8_t *memory_ = nullptr;

  uint16_t vendor_ = 0;
  uint16_t product_ = 0;
  uint16_t release_ = 0;
  uint8_t number_ = 0;
  uint8_t subclass_ = 0;
  uint8_t protocol_ = 0;
  uint8_t endpoint_ = 0;
  uint16_t packet_ = 0;

  // The interrupt OUT endpoint, or zero if the interface has none.
  uint8_t outputEndpoint_ = 0;
  uint64_t arrived_ = 0;
  std::vector<uint8_t> descriptor_;
  ReportMap reports_;
  std::string productName_;
  std::string serial_;
};
} // namespace desktop::usb_hid
