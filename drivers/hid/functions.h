/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A HID device's published functions
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "report.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/rpc/server.h>
#include <base/waiters.h>
#include <cstdint>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <hid.capnp.h>
#include <hid.rpc.h>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace desktop::hid {
// What reaches the device, which each transport does its own way.
class Transport {
public:
  virtual ~Transport() = default;

  // Whether the device is gone for good, which fails reads. A device away for a while, as a
  // Bluetooth peer is between connections, is not gone.
  virtual bool gone() const = 0;

  // A feature report's body, after its ID, or nothing if the device does not answer.
  virtual base::Async<std::optional<std::vector<uint8_t>>> getFeature(uint8_t id) = 0;

  // Writes a feature report's body, or sends an output report's. False if the device refuses.
  // `keep` is set for a class driver's output report, which a transport whose device is away for a
  // while keeps to send when it is back (HidDevice.setOutput), and clear for a program's, which it
  // refuses while the device is away instead: a program's report is a request of the moment.
  virtual base::Async<bool> setFeature(uint8_t id, std::vector<uint8_t> body) = 0;
  virtual base::Async<bool> setOutput(uint8_t id, std::vector<uint8_t> body, bool keep) = 0;
};

// What HidDevice.describe says of the device, beside its report descriptor; see drivers/hid.capnp.
struct Identity {
  uint16_t vendor = 0;
  uint16_t product = 0;
  uint16_t version = 0;
  std::string name;
  std::string serial;
  ::HidBus bus = ::HidBus::UNKNOWN;
  ::HidBoot boot = ::HidBoot::UNKNOWN;
};

// One HID device as a transport publishes it: a device of its own for each function, which the
// class driver for the function's collections binds, and the `hid` name of each, which programs
// open. Each reader has a FIFO of its own, so a program reading a function takes nothing from its
// class driver, and a program's connection reaches only the function's own reports, withheld ones
// excepted. See drivers/i2c.md#hid-devices and #programs.
//
// The transport reads the device and hands each input report to deliver(), and answers its
// provider's connect for a `hid` name with connect().
class Functions {
public:
  // Out of line, as the destructor is, since a connection's service is complete only there.
  Functions(base::Executor &executor, Transport &transport);
  ~Functions();

  Functions(const Functions &) = delete;
  Functions &operator=(const Functions &) = delete;

  // Divides the device into functions, once its report descriptor is known. Nothing is published
  // until publish().
  void start(Identity identity, std::vector<uint8_t> descriptor, ReportMap reports);
  bool started() const { return started_; }

  const Identity &identity() const { return identity_; }
  const ReportMap &reports() const { return reports_; }
  const std::vector<Function> &functions() const { return functions_; }

  // Publishes each function not yet published as a device of its own on the bus `manager` speaks
  // for, under `parent`: named `name`, with the function's suffix after a slash when there is more
  // than one, carrying its class driver's channel, and with the `hid` class programs open it by.
  // `name` is the transport's name for the whole device, which describe gives as `device`. False if
  // a publish failed, after logging it; calling again goes on from that function.
  base::Async<bool> publish(rpc::DeviceManager::Client &manager, uint32_t parent,
                            const std::string &name);

  // The Device Manager's identity for each published function's device, in the functions' order.
  const std::vector<uint64_t> &published() const { return published_; }

  // Whether `child` is one of the devices this published.
  bool publishedAs(uint64_t child) const;

  // A program opened the `hid` name of device `child`, which this published: serves `client` for
  // it. False, leaving `client` closed, for a device this did not publish.
  bool connect(uint64_t child, base::Channel client);

  // An input report arrived, starting with its ID where the descriptor declares IDs, at `time` (see
  // HidReport in drivers/hid.capnp). Queued for its function's class driver, and for each program
  // that has the function open unless its input is withheld. A report no function receives is
  // dropped.
  void deliver(const uint8_t *data, size_t length, uint64_t time);

  // The transport's device is gone: ends programs' connections, which tells one that is not reading
  // too, and fails class drivers' reads.
  void left();

  // Closes every connection, so class drivers and programs see the device end. Calls in flight
  // still finish; see finished().
  void close();

  // Whether every connection has ended and answered its last call, after which this can go.
  bool finished() const;

  // How many program connections are open, for diagnostics.
  size_t programs() const;

private:
  struct Report {
    std::vector<uint8_t> data;
    uint64_t time = 0;
  };

  class Served;

  // One reader of one function: its class driver, or a program.
  struct Connection {
    Functions *owner = nullptr;
    size_t function = 0;
    bool program = false;
    bool ended = false;
    std::deque<Report> queued;
    std::unique_ptr<Served> service;
    std::unique_ptr<rpc::HidDevice::Server> server;
  };

  // Serves `channel` for `function`, as a program's connection or its class driver's.
  Connection &serve(size_t function, base::Channel channel, bool program);

  // Drops connections that ended and answered their last call.
  void reap();

  static void ended(void *connection);

  base::Executor &executor_;
  Transport &transport_;
  bool started_ = false;
  Identity identity_;
  std::string device_;
  std::vector<uint8_t> descriptor_;
  ReportMap reports_;
  std::vector<Function> functions_;
  std::vector<uint64_t> published_;

  // Every connection. A list, since servers and their services refer to their entries.
  std::list<Connection> connections_;

  // Reads waiting for a report, woken when one is queued, when a connection ends and when the
  // device goes.
  base::Waiters ready_;
};
} // namespace desktop::hid
