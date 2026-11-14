/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HID over GATT
 *   Desktop Drivers
 **********************************************************/
#pragma once

#include "pw_bluetooth_sapphire/internal/host/gap/low_energy_connection_handle.h"
#include "pw_bluetooth_sapphire/internal/host/gatt/gatt.h"

#include <base/async.h>
#include <base/executor.h>
#include <base/waiters.h>
#include <cstdint>
#include <deque>
#include <hid.capnp.h>
#include <hid.rpc.h>
#include <memory>
#include <string>
#include <vector>

namespace desktop::bluetooth {
class HidPeer;

// The published device, as its class driver reaches it.
class HidPeerService : public rpc::HidDevice::Service {
public:
  explicit HidPeerService(HidPeer &peer) : peer_(peer) {}

  base::rpc::Handled describe(DescribeContext context) override;
  base::rpc::Handled read(ReadContext context) override;
  base::rpc::Handled getFeature(GetFeatureContext context) override;
  base::rpc::Handled setFeature(SetFeatureContext context) override;

private:
  HidPeer &peer_;
};

// One HID peer over LE, by the HID over GATT profile: its report map, its identity from the Device
// Information service's PnP ID, and its input reports, which it notifies. Each report gets the ID
// its characteristic's Report Reference names put in front when the map declares IDs, since HOGP
// leaves the ID out. The driver publishes it as a HidDevice (drivers/hid.capnp), so the class
// driver for its collections binds it as one over USB or I2C.
//
// A bonded peer keeps its device across disconnections: reads wait for the next connection, which
// attaches again, so the device keeps one name through every sleep and wake. A peer the driver
// forgets, or loses with its controller turned off, ends instead.
class HidPeer {
public:
  struct Report {
    std::vector<uint8_t> data;
    uint64_t time = 0;
  };

  HidPeer(base::Executor &executor, bt::gatt::GATT &gatt, bt::PeerId peer, std::string name);

  // Reads the HID service over a link already encrypted, as its characteristics require, and
  // subscribes to its input reports. False if the peer has no HID service this can read. The report
  // map and identity are read once; a later attach only subscribes again, since Sapphire discovers
  // a peer's services afresh on each connection.
  base::Async<bool> attach();

  // The link went away. Reads wait for the next attach.
  void detach();

  // The peer is forgotten: its link goes, reads fail, and the device's server closes, so its class
  // driver sees the device end. Kept until finished, since calls may still be in flight.
  void end();
  bool gone() const { return gone_; }
  bool finished() const { return !server || (server->finished() && server->idle()); }

  bt::PeerId peer() const { return peer_; }
  const std::string &name() const { return name_; }
  bool connected() const { return connected_; }
  uint16_t vendor() const { return vendor_; }
  uint16_t product() const { return product_; }
  uint16_t version() const { return version_; }
  const std::vector<uint8_t> &reportMap() const { return reportMap_; }
  uint64_t received() const { return received_; }

  std::deque<Report> &queued() { return queued_; }
  base::Waiters &ready() { return ready_; }

  // The link, held while connected; dropping it disconnects.
  std::unique_ptr<bt::gap::LowEnergyConnectionHandle> connection;

  // The name the driver published the device under, empty until it has, and the Device Manager's
  // identifier for it.
  std::string device;
  uint64_t deviceId = 0;
  std::unique_ptr<HidPeerService> service;
  std::unique_ptr<rpc::HidDevice::Server> server;

private:
  base::Executor &executor_;
  bt::gatt::GATT &gatt_;
  bt::PeerId peer_;
  std::string name_;
  bool connected_ = false;
  bool gone_ = false;
  bool identified_ = false;
  uint16_t vendor_ = 0;
  uint16_t product_ = 0;
  uint16_t version_ = 0;
  std::vector<uint8_t> reportMap_;
  std::deque<Report> queued_;
  base::Waiters ready_;
  uint64_t received_ = 0;

  // Incremented each attach, so a notification arriving for a link already replaced is dropped.
  uint64_t generation_ = 0;
};
} // namespace desktop::bluetooth
