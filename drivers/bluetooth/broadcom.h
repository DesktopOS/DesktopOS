/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HCI over Broadcom's PCIe transport
 *   Desktop Drivers
 **********************************************************/
/*
 * Adapted from Linux's hci_bcm4377.c, under its MIT license.
 * Copyright (C) The Asahi Linux Contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#pragma once

#include "../firmware/node.h"
#include "../vendorfirmware/vendorfirmware.h"
#include "broadcom_firmware.h"
#include "broadcom_rings.h"
#include "pcie.h"
#include "pw_bluetooth/controller.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/rpc/client.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <chrono>
#include <cstdint>
#include <deque>
#include <device.rpc.h>
#include <functional>
#include <memory>
#include <optional>
#include <pci.rpc.h>
#include <span>
#include <string>
#include <vector>

namespace desktop::bluetooth {
// The Bluetooth half of the Broadcom card in an Apple silicon Mac, reached over PCIe as Linux's
// hci_bcm4377 reaches it (drivers/bluetooth.md#the-broadcom-transport). Its ROM fetches the
// firmware from the host's memory, and the firmware then takes and gives packets through the rings
// of broadcom_rings.h. One message interrupt says that it got further in starting, or put
// something in a ring.
//
// It loses everything in a reset, so start() also gives it its calibration and its address. It is
// Sapphire's transport from then on, and outlives each transport lent it.
class BroadcomController final : public pw::bluetooth::Controller, public PcieLink {
public:
  // The PCI device it is, a BCM4387.
  static constexpr const char *kDevice = "pci:14e4:5f71";

  BroadcomController(base::Executor &executor, std::string name);
  ~BroadcomController() override;

  // Maps the function, resets it, and finds its firmware and what the devicetree says of it.
  // `function` speaks PciFunction (drivers/pci.capnp). False for one this cannot start.
  base::Async<bool> open(base::Pageset configuration, size_t offset, size_t size,
                         base::Device access, rpc::DeviceManager::Client &manager,
                         base::Channel function);

  // PcieLink. Its faults are firmware that stopped and an HCI Hardware Error.
  base::Async<bool> start() override;
  bool running() const override;
  base::Async<bool> sleep(bool idle) override;
  base::Async<bool> wake() override;
  void setFaulted(std::function<void(const char *)> faulted) override {
    onFault_ = std::move(faulted);
  }

  // pw::bluetooth::Controller.
  void SetEventFunction(DataFunction function) override { event_ = std::move(function); }
  void SetReceiveAclFunction(DataFunction function) override { acl_ = std::move(function); }
  void SetReceiveScoFunction(DataFunction function) override { sco_ = std::move(function); }
  void SetReceiveIsoFunction(DataFunction) override {}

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
  // Memory the controller reaches as one run.
  struct Shared {
    base::Pageset pages;
    base::Vmar mapping;
    uint8_t *bytes = nullptr;
    uint64_t address = 0;
  };

  // A packet to or from the controller, and the ring it goes by.
  struct Packet {
    broadcom::Transfer ring;
    std::vector<uint8_t> bytes;
  };

  uint32_t read(unsigned window, uint32_t offset) const;
  void write(unsigned window, uint32_t offset, uint32_t value);
  bool share(Shared &memory, size_t size);

  base::Async<bool> pause(std::chrono::milliseconds length);
  // Waits until `done` holds, for at most `limit`, looking again at each interrupt.
  base::Async<bool> waitFor(std::function<bool()> done, std::chrono::milliseconds limit);

  // The steps of start: the function as after power on and its windows opened, what the chip is,
  // its firmware fetched and running, the rings made, and its calibration and address sent.
  base::Async<bool> resetFunction();
  bool identify();
  base::Async<bool> boot();
  base::Async<bool> connect();
  base::Async<bool> makeRings();
  base::Async<bool> configure();
  base::Async<bool> setAddress();

  // Sends a command and returns the parameters of its Command Complete after the status, or
  // nothing if it failed or there was none. Before Sapphire.
  base::Async<std::optional<std::vector<uint8_t>>> request(std::vector<uint8_t> command);
  base::Async<bool> sendAll(const std::vector<std::vector<uint8_t>> &commands, const char *what);

  std::optional<uint16_t> enqueue(broadcom::Transfer ring, std::span<const uint8_t> packet);
  // Queues one of Sapphire's packets, and puts what is queued in the rings as they have room.
  void send(broadcom::Transfer ring, pw::span<const std::byte> packet);
  void flush();

  base::Task pump();
  void look();
  void deliver(const Packet &packet);
  void fault(const char *why);

  base::Executor &executor_;
  std::string name_;
  PcieFunction function_;
  std::unique_ptr<base::rpc::Client> busTransport_;
  std::unique_ptr<rpc::PciFunction::Client> bus_;

  // What the card is, and what it is started with.
  std::string board_;
  drivers::Properties properties_;
  drivers::VendorFirmware files_;
  std::optional<broadcom::Chip> chip_;
  std::vector<uint8_t> firmware_;
  std::vector<uint8_t> settings_;

  Shared memory_;
  std::optional<broadcom::Rings> rings_;

  // How far the controller says it got: its ROM and firmware, and then the firmware's half of the
  // rings. `reachable_` is false while it is being reset, when its registers must not be read.
  bool reachable_ = false;
  bool fresh_ = false;
  uint32_t stage_ = 0;
  uint32_t link_ = 0;
  base::Waiters changed_;

  // The control messages and commands that were taken, and the last Command Complete, for start.
  std::vector<uint16_t> controlTaken_;
  std::optional<std::vector<uint8_t>> answer_;

  // Started: ready for HCI. Asleep: suspended, with packets held. Dozing: told to rest by the last
  // sleep, which wake ends.
  bool started_ = false;
  bool asleep_ = false;
  bool dozing_ = false;
  bool faulted_ = false;

  DataFunction event_;
  DataFunction acl_;
  DataFunction sco_;
  pw::Callback<void(pw::Status)> error_;
  std::function<void(const char *)> onFault_;
  bool running_ = false;

  std::deque<std::vector<uint8_t>> commands_;
  std::deque<std::vector<uint8_t>> data_;
  std::deque<std::vector<uint8_t>> voice_;

  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};
} // namespace desktop::bluetooth
