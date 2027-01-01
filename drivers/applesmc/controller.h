/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The system management controller of a Mac
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../rtkit/coprocessor.h"
#include "keys.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <cstdint>
#include <device.capnp.h>
#include <device.rpc.h>
#include <devicetree.capnp.h>
#include <devicetree.rpc.h>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// The system management controller (SMC), a coprocessor that runs a Mac's power, battery and fans.
// Its values are keys, which are read here, and three are written: what the machine is about to do,
// whether the SMC says so when something happens, and the power of the wireless card.
// Its node also names the values the machine's power chip keeps about starts and stops. See
// drivers/README.md#a-macs-smc.
namespace desktop::apple_smc {
// Something the SMC measures, which its node in the devicetree names.
struct Sensor {
  enum class Kind { kTemperature, kFan, kPower };
  Kind kind = Kind::kTemperature;
  std::string name;
  uint32_t key = 0;

  // The key of a fan's top speed, or zero.
  uint32_t highest = 0;
};

class Controller {
public:
  Controller(base::Executor &executor, std::string name, base::Channel transport);

  const std::string &name() const { return name_; }

  // `reason` says why it did not start.
  base::Async<bool> start(rpc::DeviceManager::Client &manager, uint64_t memoryAddress,
                          const char *&reason);

  // Returns only if the machine is still on. The SMC restarts it unless the power chip says that it
  // is to stay off.
  base::Async<bool> turnOff();

  // Has the next start taken as one that was asked for, rather than as one after a failure.
  base::Async<bool> expectRestart();

  // Turns on what a pin switches the power of, which is off until something does: the Wi-Fi and
  // Bluetooth card, the HDMI port, or the chip that makes HDMI of what a display sends.
  // kAccessDenied for any other pin.
  base::Async<SystemCallError> turnOn(uint16_t pin);

  // A key's value, or nothing if the SMC does not have it or did not answer.
  base::Async<std::optional<Value>> read(uint32_t key);
  base::Async<std::optional<int64_t>> number(uint32_t key);

  // What is told of each notice from when it starts.
  void onNotice(std::function<void(Notice)> told) { told_ = std::move(told); }

  // What there is to measure, in the devicetree's order.
  const std::vector<Sensor> &sensors() const { return sensors_; }

private:
  struct Node {
    Node(base::Executor &executor, base::Channel channel)
        : transport(executor, std::move(channel), rpc::DevicetreeNode::kInterfaceId),
          client(transport) {
      transport.start();
    }
    base::rpc::Client transport;
    rpc::DevicetreeNode::Client client;
  };
  using Children = std::vector<std::pair<std::string, std::vector<std::string>>>;

  static base::Async<Children> children(rpc::DevicetreeNode::Client &of);
  base::Async<std::unique_ptr<Node>> child(rpc::DevicetreeNode::Client &of, std::string path);
  base::Async<std::unique_ptr<Node>> part(const char *identifier);

  base::Async<bool> forgetFailures();
  base::Async<bool> findSensors();
  base::Async<bool> setClock();
  base::Async<uint64_t> chip(const char *which);
  base::Async<bool> setChip(const char *which, uint8_t value);

  volatile uint8_t *find(uint64_t address, size_t size) const;
  void take(uint64_t message);
  void answered(uint64_t message);
  base::Async<std::optional<uint64_t>> ask(uint8_t command, uint32_t key, uint16_t size);
  base::Async<bool> write(uint32_t key, uint32_t value, uint8_t size);

  base::Executor &executor_;
  std::string name_;

  // Held from a command until what it left in memory has been read, and to write one's value.
  base::AsyncMutex lock_;

  // Fires once a command has been answered, or has waited long enough.
  base::Timer timer_;
  base::rpc::Client transport_;
  rpc::DevicetreeNode::Client node_;
  std::unique_ptr<rtkit::Coprocessor> coprocessor_;

  // The node that names the power chip's values, if there is one.
  std::unique_ptr<Node> restarter_;
  std::vector<Sensor> sensors_;
  std::function<void(Notice)> told_;

  // The coprocessor's memory, and where in it a key's value goes.
  drivers::Registers memory_;
  uint64_t memoryAddress_ = 0;
  volatile uint32_t *values_ = nullptr;

  // The type and size of each key's value that has been asked for. No size is a key there is not.
  struct Shape {
    uint32_t type = 0;
    uint8_t size = 0;
  };
  std::map<uint32_t, Shape> shapes_;

  // The command that waits for its answer, if one does.
  bool asking_ = false;
  uint64_t identifier_ = 0;
  bool wantsAddress_ = false;
  std::optional<uint64_t> answer_;
};
} // namespace desktop::apple_smc
