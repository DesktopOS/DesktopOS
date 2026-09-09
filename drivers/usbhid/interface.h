/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   USB HID interfaces
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "report.h"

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
// The keyboard and the pointer driver share everything up to the meaning of a report: both take one
// HID interface from the Device Manager, read what it says it sends, and then read reports off its
// interrupt endpoint until the device goes away.
class Interface {
public:
  explicit Interface(base::Executor &executor) : executor_(executor) {}

  // Takes what the Device Manager handed over: opens the transport, checks this is a HID interface
  // with an interrupt IN endpoint, reads and parses its report descriptor, and asks the device to
  // report only when something changes. False is a device this driver cannot drive, which is a
  // decline and not a failure.
  base::Async<bool> open(std::string name, ChannelHandle transport);

  // One report, however many bytes arrived, and zero once the device is gone. Stays pending for as
  // long as the device has nothing to say.
  base::Async<size_t> read();

  // The report the last read returned, which is the report body: the id, where the descriptor
  // declares ids, is `identifier`.
  const uint8_t *report() const;
  uint8_t identifier() const { return identifier_; }

  const std::string &name() const { return name_; }
  const ReportMap &reports() const { return reports_; }
  uint16_t vendor() const { return vendor_; }
  uint16_t product() const { return product_; }
  bool online() const { return online_; }

  // The device is gone, or this driver is being taken off it. Ends a pending read.
  void detach();

private:
  struct Io {
    SystemCallError status = SystemCallError::kUnexpected;
    uint32_t transferred = 0;
    bool ok() const { return status == SystemCallError::kSuccess; }
  };

  base::Async<Io> control(uint8_t requestType, uint8_t request, uint16_t value, uint16_t index,
                          size_t offset, size_t length);
  base::Async<Io> transfer(uint8_t endpoint, size_t offset, size_t length);
  base::Async<bool> clearHalt();

  // How long this interface's report descriptor is, out of the configuration descriptor the device
  // is asked for. Zero where the interface has no HID descriptor naming one.
  base::Async<size_t> reportDescriptorLength();
  base::Async<bool> readReportDescriptor(size_t length);

  base::Executor &executor_;
  std::string name_;
  bool online_ = false;

  base::Channel channel_;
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
  ReportMap reports_;
};
} // namespace desktop::usb_hid
