/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HCI over USB
 *   Desktop Drivers
 **********************************************************/
#pragma once

#include "intel.h"
#include "links.h"
#include "pw_bluetooth/controller.h"
#include "reassembler.h"
#include "usbvoice.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/rpc/client.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <usb.capnp.h>
#include <usb.rpc.h>
#include <vector>

namespace desktop::bluetooth {
// A controller reached over USB, by the HCI USB transport (Core 5.3, Vol 4, Part B): commands go
// out as class requests on the control endpoint, events come in on the interrupt endpoint, and
// ACL data goes both ways on the bulk endpoints. It reads both IN endpoints from open for as long
// as it lives, and like H4Controller outlives each Sapphire transport lent it.
//
// Before Sapphire, it is the Intel loader's link (intel.h): it sends commands on the control
// endpoint or, as an Intel bootloader takes Secure Send, on the bulk endpoint, and takes events,
// which a bootloader also sends on the bulk endpoint. Events arriving while no transport is lent
// it are kept for the loader; ACL data is dropped. Voice crosses the controller's second interface
// (usbvoice.h).
//
// It lets Xhci suspend the controller once the bus has been quiet for a while (usb.capnp's
// allowSuspend), by default only while the controller has no connection, which it counts from the
// events passing through; the reads stay pending, and the controller's remote wakeup resumes it.
class UsbController final : public pw::bluetooth::Controller, public IntelLink {
public:
  UsbController(base::Executor &executor, std::string name, base::Channel transport);
  ~UsbController() override;

  // Opens the interface: its endpoints, and the buffer its transfers copy through, then starts
  // reading. False for an interface without the interrupt IN and bulk IN and OUT endpoints of a
  // controller's HCI interface, such as its SCO interface.
  base::Async<bool> open();

  uint16_t vendor() const { return vendor_; }
  uint16_t product() const { return product_; }
  const std::string &name() const override { return name_; }
  bool gone() const { return failed_; }

  // Sends a command, its opcode, length and parameters, as the control endpoint takes it. False if
  // the device refused it or is gone.
  base::Async<bool> command(std::vector<uint8_t> packet);

  // Sends a command on the bulk OUT endpoint, as an Intel bootloader takes Secure Send.
  base::Async<bool> bulkCommand(std::vector<uint8_t> packet);

  // The next event kept for the loader, from either endpoint, or nothing once `limit` passes or the
  // device is gone.
  base::Async<std::optional<std::vector<uint8_t>>> event(std::chrono::milliseconds limit) override;

  // Whether the bulk IN endpoint carries events rather than ACL data, as an Intel bootloader's
  // does.
  void setBulkEvents(bool events);

  // IntelLink: a secure command goes on the bulk endpoint, the bootloader's events come on it while
  // downloading, and Intel Reset is sent on the control endpoint, which the controller may reset
  // before the transfer finishes.
  base::Async<bool> send(std::vector<uint8_t> packet, bool secure) override {
    co_return secure ? co_await bulkCommand(std::move(packet))
                     : co_await command(std::move(packet));
  }
  void downloading(bool downloading) override { setBulkEvents(downloading); }
  base::Async<bool> boot(std::vector<uint8_t> packet) override {
    co_return co_await command(std::move(packet));
  }
  base::Async<bool> booted(bool) override { co_return true; }

  // Whether Xhci may suspend the controller while it has a connection, rather than only while it
  // has none (bluetooth.capnp's setSuspend).
  void setSuspendConnected(bool allowed);

  void SetEventFunction(DataFunction function) override { event_ = std::move(function); }
  void SetReceiveAclFunction(DataFunction function) override { acl_ = std::move(function); }
  void SetReceiveScoFunction(DataFunction function) override { sco_ = std::move(function); }
  void SetReceiveIsoFunction(DataFunction function) override { iso_ = std::move(function); }

  void Initialize(pw::Callback<void(pw::Status)> complete,
                  pw::Callback<void(pw::Status)> error) override;
  void Close(pw::Callback<void(pw::Status)> callback) override;

  void SendCommand(pw::span<const std::byte> command) override;
  void SendAclData(pw::span<const std::byte> data) override;
  void SendScoData(pw::span<const std::byte> data) override;
  void SendIsoData(pw::span<const std::byte>) override {}

  void ConfigureSco(ScoCodingFormat, ScoEncoding, ScoSampleRate,
                    pw::Callback<void(pw::Status)> callback) override;
  void ResetSco(pw::Callback<void(pw::Status)> callback) override;
  void GetFeatures(pw::Callback<void(FeaturesBits)> callback) override;
  void
  EncodeVendorCommand(pw::bluetooth::VendorCommandParameters parameters,
                      pw::Callback<void(pw::Result<pw::span<const std::byte>>)> callback) override;

private:
  struct Io {
    SystemCallError status = SystemCallError::kUnexpected;
    uint32_t transferred = 0;
    bool ok() const { return status == SystemCallError::kSuccess; }
  };

  base::Async<Io> control(size_t offset, size_t length);
  base::Async<Io> transfer(uint8_t endpoint, size_t offset, size_t length, bool patient);
  base::Async<bool> clearHalt(uint8_t endpoint);

  base::Task readEvents();
  base::Task readBulk();
  base::Task writeCommands();
  base::Task writeAcl();

  // A whole event, from either endpoint: to Sapphire while a transport is lent, else to the loader.
  void deliverEvent(const uint8_t *bytes, size_t length);

  // Follows the connections an event makes or ends, and tells Xhci whether it may suspend the
  // controller when that changes.
  void countLinks(const uint8_t *bytes, size_t length);
  void updateSuspend();
  base::Task tellSuspend();
  void fail(const char *why);

  base::Executor &executor_;
  std::string name_;
  base::Channel channel_;
  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::UsbDevice::Client> usb_;

  base::Pageset buffer_;
  base::Vmar mapping_;
  uint8_t *memory_ = nullptr;

  uint16_t vendor_ = 0;
  uint16_t product_ = 0;
  uint8_t eventsIn_ = 0;
  uint16_t eventPacket_ = 0;
  uint8_t bulkIn_ = 0;
  uint8_t bulkOut_ = 0;

  DataFunction event_;
  DataFunction acl_;
  DataFunction sco_;
  DataFunction iso_;
  pw::Callback<void(pw::Status)> error_;

  Reassembler events_ = Reassembler::events();
  Reassembler bulkEvents_ = Reassembler::events();
  Reassembler aclIn_ = Reassembler::acl();
  bool bulkCarriesEvents_ = false;
  UsbVoice voice_;

  // Events for the loader, and the packets waiting to go out, each sent by its own task in order.
  std::deque<std::vector<uint8_t>> kept_;
  base::Waiters arrived_;
  std::deque<std::vector<uint8_t>> commands_;
  std::deque<std::vector<uint8_t>> outgoing_;
  base::Waiters queued_;

  // The handles of the controller's connections, and whether Xhci may suspend it while there are
  // any; what Xhci should be told, what it was, and whether tellSuspend is telling it.
  Links links_;
  bool suspendConnected_ = false;
  bool suspendWanted_ = true;
  std::optional<bool> suspendTold_;
  bool telling_ = false;

  bool running_ = false;
  bool failed_ = false;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};
} // namespace desktop::bluetooth
