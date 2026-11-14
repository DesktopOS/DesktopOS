/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HCI over a byte stream (H4)
 *   Desktop Drivers
 **********************************************************/
#pragma once

#include "pw_bluetooth/controller.h"

#include <base/channel.h>
#include <base/executor.h>
#include <base/rpc/client.h>
#include <base/waiters.h>
#include <cstdint>
#include <memory>
#include <serial.capnp.h>
#include <serial.rpc.h>
#include <string>
#include <vector>

namespace desktop::bluetooth {
// A controller reached through a serial port, as QEMU's virtio console reaches RootCanal and a UART
// reaches a board's controller. H4 puts a byte naming the packet's kind before each HCI packet:
// commands and events, ACL, SCO and ISO data. Packets are sent in the order Sapphire hands them
// over, several to a write when they queue faster than the port takes them.
//
// It outlives each Sapphire transport the driver brings up over it: one reader and one writer run
// from the first Initialize for as long as it lives, and between a Close and the next Initialize
// what the port sends is dropped, as is a packet cut short by the Close.
class H4Controller final : public pw::bluetooth::Controller {
public:
  H4Controller(base::Executor &executor, std::string name, base::Channel port);
  ~H4Controller() override;

  void SetEventFunction(DataFunction function) override { event_ = std::move(function); }
  void SetReceiveAclFunction(DataFunction function) override { acl_ = std::move(function); }
  void SetReceiveScoFunction(DataFunction function) override { sco_ = std::move(function); }
  void SetReceiveIsoFunction(DataFunction function) override { iso_ = std::move(function); }

  void Initialize(pw::Callback<void(pw::Status)> complete,
                  pw::Callback<void(pw::Status)> error) override;
  void Close(pw::Callback<void(pw::Status)> callback) override;

  void SendCommand(pw::span<const std::byte> command) override { send(kCommand, command); }
  void SendAclData(pw::span<const std::byte> data) override { send(kAcl, data); }
  void SendScoData(pw::span<const std::byte> data) override { send(kSco, data); }
  void SendIsoData(pw::span<const std::byte> data) override { send(kIso, data); }

  void ConfigureSco(ScoCodingFormat, ScoEncoding, ScoSampleRate,
                    pw::Callback<void(pw::Status)> callback) override;
  void ResetSco(pw::Callback<void(pw::Status)> callback) override;
  void GetFeatures(pw::Callback<void(FeaturesBits)> callback) override;
  void
  EncodeVendorCommand(pw::bluetooth::VendorCommandParameters parameters,
                      pw::Callback<void(pw::Result<pw::span<const std::byte>>)> callback) override;

private:
  static constexpr uint8_t kCommand = 0x01;
  static constexpr uint8_t kAcl = 0x02;
  static constexpr uint8_t kSco = 0x03;
  static constexpr uint8_t kEvent = 0x04;
  static constexpr uint8_t kIso = 0x05;

  void send(uint8_t kind, pw::span<const std::byte> packet);
  base::Task read();
  base::Task write();

  // Hands over every whole packet at the front of `received_`. False if the stream holds a kind
  // H4 does not define, after which it cannot be followed.
  bool deliver();
  void fail(const char *why);

  base::Executor &executor_;
  std::string name_;
  base::rpc::Client transport_;
  rpc::SerialPort::Client port_;

  DataFunction event_;
  DataFunction acl_;
  DataFunction sco_;
  DataFunction iso_;
  pw::Callback<void(pw::Status)> error_;

  std::vector<uint8_t> received_;
  std::vector<uint8_t> outgoing_;
  base::Waiters queued_;
  bool started_ = false;
  bool running_ = false;
  bool failed_ = false;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};
} // namespace desktop::bluetooth
