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

#include "../hid/report.h"

#include <algorithm>
#include <base/async.h>
#include <base/executor.h>
#include <base/waiters.h>
#include <cstdint>
#include <deque>
#include <functional>
#include <hid.capnp.h>
#include <hid.rpc.h>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace desktop::bluetooth {
class HidPeer;

// One published function of a peer, as its class driver reaches it.
class HidPeerService : public rpc::HidDevice::Service {
public:
  HidPeerService(HidPeer &peer, size_t function) : peer_(peer), function_(function) {}

  base::rpc::Handled describe(DescribeContext context) override;
  base::rpc::Handled read(ReadContext context) override;
  base::rpc::Handled getFeature(GetFeatureContext context) override;
  base::rpc::Handled setFeature(SetFeatureContext context) override;
  base::rpc::Handled setOutput(SetOutputContext context) override;

private:
  HidPeer &peer_;
  size_t function_;
};

// One HID peer over LE, by the HID over GATT profile: its report map, its identity from the Device
// Information service's PnP ID, and its input reports, which it notifies. Each report gets the ID
// its characteristic's Report Reference names put in front when the map declares IDs, since HOGP
// leaves the ID out. The driver publishes a HidDevice (drivers/hid.capnp) for each of its
// functions, so the class driver for each function's collections binds it as one over USB or I2C.
//
// Its battery's charge comes from the Battery service, when it has one: read as it attaches and
// followed through notifications while it stays connected. Output reports, such as a keyboard's
// lights, are writes to the Report characteristics whose Report Reference says output; the last of
// each ID is kept and written again on each attach, since a peer comes back from a disconnection
// with its lights out.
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

  // `changed` hears the battery's charge change while the peer is connected.
  HidPeer(base::Executor &executor, bt::gatt::GATT &gatt, bt::PeerId peer, std::string name,
          std::function<void()> changed);

  // Reads the HID service over a link already encrypted, as its characteristics require, and
  // subscribes to its input reports, then reads the battery's charge and subscribes to it. False if
  // the peer has no HID service this can read; a battery this cannot read is left unknown. The
  // report map and identity are read once; a later attach only subscribes again, since Sapphire
  // discovers a peer's services afresh on each connection.
  base::Async<bool> attach();

  // The link went away. Reads wait for the next attach, and the battery's charge is unknown.
  void detach();

  // Sends an output report's body, or keeps it for the next attach while disconnected. False if
  // the peer has no such report, or refused the write.
  base::Async<bool> output(uint8_t reportId, std::vector<uint8_t> body);

  // The peer is forgotten: its link goes, reads fail, and the devices' servers close, so their
  // class drivers see the devices end. Kept until finished, since calls may still be in flight.
  void end();
  bool gone() const { return gone_; }
  bool finished() const {
    return std::all_of(servers.begin(), servers.end(),
                       [](const auto &server) { return server->finished() && server->idle(); });
  }

  bt::PeerId peer() const { return peer_; }
  const std::string &name() const { return name_; }
  bool connected() const { return connected_; }
  uint16_t vendor() const { return vendor_; }
  uint16_t product() const { return product_; }
  uint16_t version() const { return version_; }
  const std::vector<uint8_t> &reportMap() const { return reportMap_; }
  uint64_t received() const { return received_; }

  // The battery's charge in percent, or -1 while disconnected or for a peer without a Battery
  // service this could read.
  int battery() const { return battery_; }

  // The functions the peer is published as, known once attach has read its report map, and the
  // reports waiting for each.
  const std::vector<::desktop::hid::Function> &functions() const { return functions_; }
  std::deque<Report> &queued(size_t function) { return queued_[function]; }
  base::Waiters &ready() { return ready_; }

  // The link, held while connected; dropping it disconnects.
  std::unique_ptr<bt::gap::LowEnergyConnectionHandle> connection;

  // The name the driver published the peer under, empty until it has, with each function's
  // device, if more than one, under it; and the Device Manager's identifier for each function's.
  std::string device;
  std::vector<uint64_t> deviceIds;
  std::vector<std::unique_ptr<HidPeerService>> services;
  std::vector<std::unique_ptr<rpc::HidDevice::Server>> servers;

private:
  // Writes an output report to the characteristic the current attach found for its ID.
  base::Async<bool> write(uint8_t reportId, const std::vector<uint8_t> &body);

  // Reads the Battery Level and subscribes to it, for the attach numbered `generation`.
  base::Async<bool> followBattery(bt::gatt::RemoteService::WeakPtr service, uint64_t generation);
  void charged(const uint8_t *value, size_t size);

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
  ::desktop::hid::ReportMap reports_;
  std::vector<::desktop::hid::Function> functions_;
  std::vector<std::deque<Report>> queued_;
  base::Waiters ready_;
  uint64_t received_ = 0;
  int battery_ = -1;
  std::function<void()> changed_;

  // Incremented each attach, so a notification arriving for a link already replaced is dropped.
  uint64_t generation_ = 0;

  // The HID service and its output Report characteristics by ID, with whether each takes a write
  // request rather than only a write command, as the current attach found them; and the last
  // output report of each ID sent.
  bt::gatt::RemoteService::WeakPtr service_;
  std::map<uint8_t, std::pair<bt::gatt::CharacteristicHandle, bool>> outputs_;
  std::map<uint8_t, std::vector<uint8_t>> sent_;
};
} // namespace desktop::bluetooth
