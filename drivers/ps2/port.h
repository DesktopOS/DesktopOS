/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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

// Device responses. Every command is acknowledged before its own reply, and a device that does not
// acknowledge cannot be driven. Resend requests are not implemented, so a device asking for one is
// treated as refusing.
constexpr uint8_t kAcknowledge = 0xfa;
constexpr uint8_t kSelfTestPassed = 0xaa;

// The commands the two drivers send.
constexpr uint8_t kSetScanCodeSet = 0xf0;
constexpr uint8_t kIdentify = 0xf2;
constexpr uint8_t kSetSampleRate = 0xf3;
constexpr uint8_t kEnableReporting = 0xf4;
constexpr uint8_t kSetDefaults = 0xf6;
constexpr uint8_t kReset = 0xff;

// How long a reset is given to answer, in milliseconds: its acknowledgement and then its self test,
// as long as Linux's libps2 gives one.
constexpr uint32_t kResetWait = 4000;

// The keyboard and mouse drivers share everything except byte interpretation: each takes one port
// from the Device Manager, resets its device, identifies it, and reads bytes until the controller
// goes away.
class Port {
public:
  explicit Port(base::Executor &executor) : executor_(executor) {}

  // Takes what the Device Manager provided and identifies the device: `identity` receives the
  // Identify reply, two bytes starting with 0xab for a keyboard or one byte for a pointer.
  // `expected` is how many bytes the caller's device kind replies with, since asking for more than
  // a command sends waits out the controller's full timeout.
  //
  // False if the device did not reply, which is a decline rather than a failure: the other driver
  // is offered the same port and asks its own question.
  base::Async<bool> open(std::string name, base::Channel transport, uint32_t expected,
                         std::vector<uint8_t> &identity);

  // Resets the device and waits for its self test. `responses` is how many bytes follow the
  // acknowledgement: one for a keyboard, two for a pointer, which also sends its identity. Done
  // after identification so the count is known.
  base::Async<bool> reset(uint32_t responses);

  // Sends one byte and returns whether the device acknowledged it. `answer`, if given, receives up
  // to `responses` further bytes. `wait` is in milliseconds, zero for the controller's usual
  // second.
  base::Async<bool> command(uint8_t byte, uint32_t responses = 0,
                            std::vector<uint8_t> *answer = nullptr, uint32_t wait = 0);

  // Bytes the device sent unprompted, and when the interrupt that brought each arrived.
  struct Received {
    std::vector<uint8_t> bytes;
    std::vector<uint64_t> times;
  };

  // Up to `count` bytes the device sent unprompted; empty once the port is gone. Pending while the
  // device has nothing to send.
  base::Async<Received> read(uint32_t count);

  const std::string &name() const { return name_; }
  base::Executor &executor() const { return executor_; }
  bool online() const { return online_; }

  // How the last command that failed did, such as "0xff was answered 0xfe" or "0xf4 timed out",
  // for a driver to say why its device did not start.
  const std::string &failure() const { return failure_; }

  // The port is gone, or this driver is being detached. Ends a pending read.
  void detach();

private:
  base::Executor &executor_;
  std::string name_;
  bool online_ = false;
  std::string failure_;

  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::Ps2Port::Client> port_;
};
} // namespace desktop::ps2
