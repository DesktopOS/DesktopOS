/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   PS/2 ports
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/rpc/client.h>
#include <cstdint>
#include <memory>
#include <ps2.capnp.h>
#include <ps2.rpc.h>
#include <string>
#include <vector>

namespace desktop::ps2 {

// What a device answers with. Every command is acknowledged before its own answer, and a device
// that will not acknowledge is one this cannot drive; a request to send the last byte again is not
// implemented, so a device that asks reads as one that refused.
constexpr uint8_t kAcknowledge = 0xfa;
constexpr uint8_t kSelfTestPassed = 0xaa;

// The commands both drivers send between them.
constexpr uint8_t kSetScanCodeSet = 0xf0;
constexpr uint8_t kIdentify = 0xf2;
constexpr uint8_t kSetSampleRate = 0xf3;
constexpr uint8_t kEnableReporting = 0xf4;
constexpr uint8_t kReset = 0xff;

// The keyboard and the mouse driver share everything up to the meaning of a byte: both take one
// port from the Device Manager, reset the device on it, ask what it is, and then read bytes until
// the controller goes away.
class Port {
public:
  explicit Port(base::Executor &executor) : executor_(executor) {}

  // Takes what the Device Manager handed over and asks the device what it is: `identity` comes back
  // with what Identify answered, which is two bytes beginning 0xab for a keyboard and one for a
  // pointer. `expected` is how many the caller's own device answers with, because a command asked
  // for more bytes than it sends waits out the controller's whole timeout.
  //
  // False is a port whose device did not answer, which is a decline rather than a failure: the
  // other driver is offered the same port and asks its own question of it.
  base::Async<bool> open(std::string name, ChannelHandle transport, uint32_t expected,
                         std::vector<uint8_t> &identity);

  // Resets the device and waits for its self test. `responses` is what this device answers with
  // past the acknowledgement: one byte for a keyboard and two for a pointer, which volunteers its
  // identity. Done after the identity is known, so that the count is exact.
  base::Async<bool> reset(uint32_t responses);

  // Sends one byte and answers whether the device acknowledged it. `answer`, where given, collects
  // up to `responses` further bytes.
  base::Async<bool> command(uint8_t byte, uint32_t responses = 0,
                            std::vector<uint8_t> *answer = nullptr);

  // Up to `count` bytes the device sent on its own, and empty once the port is gone. Stays pending
  // for as long as the device has nothing to say.
  base::Async<std::vector<uint8_t>> read(uint32_t count);

  const std::string &name() const { return name_; }
  bool online() const { return online_; }

  // The port is gone, or this driver is being taken off it. Ends a pending read.
  void detach();

private:
  base::Executor &executor_;
  std::string name_;
  bool online_ = false;

  base::Channel channel_;
  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::Ps2Port::Client> port_;
};
} // namespace desktop::ps2
