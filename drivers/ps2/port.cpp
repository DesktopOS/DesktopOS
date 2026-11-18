/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   PS/2 ports
 *   Desktop Drivers
 **********************************************************/
#include "port.h"

#include <base/log.h>
#include <cstdio>
#include <utility>

namespace desktop::ps2 {
base::Async<bool> Port::open(std::string name, base::Channel transport, uint32_t expected,
                             std::vector<uint8_t> &identity) {
  name_ = std::move(name);
  if (!transport.valid()) {
    co_return false;
  }

  transport_ = std::make_unique<base::rpc::Client>(executor_, std::move(transport),
                                                   rpc::Ps2Port::kInterfaceId);
  port_ = std::make_unique<rpc::Ps2Port::Client>(*transport_);
  transport_->start();
  online_ = true;

  // Identify before anything else, including a reset. It is the question whose answer says which
  // driver the port belongs to, and it is answered immediately, where a reset is answered only
  // after the device's own self test has run.
  identity.clear();
  if (!(co_await command(kIdentify, expected, &identity))) {
    co_return false;
  }

  co_return true;
}

base::Async<bool> Port::reset(uint32_t responses) {
  std::vector<uint8_t> answer;
  if (!(co_await command(kReset, responses, &answer, kResetWait))) {
    co_return false;
  }

  if (answer.empty() || (answer.front() != kSelfTestPassed)) {
    char text[64];
    snprintf(text, sizeof(text), "the self test answered 0x%02x",
             answer.empty() ? 0u : static_cast<unsigned>(answer.front()));
    failure_ = answer.empty() ? "the reset was acknowledged without a self test result" : text;
    base::logError("%s did not pass its self test.", name_.c_str());
    co_return false;
  }

  co_return true;
}

base::Async<bool> Port::command(uint8_t byte, uint32_t responses, std::vector<uint8_t> *answer,
                                uint32_t wait) {
  if (!online_) {
    co_return false;
  }

  // One more than the caller asked for: the acknowledgement comes first and is this function's to
  // consume, so that a caller reads only what its command actually answered.
  auto request = port_->commandRequest();
  request.setByte(byte);
  request.setResponses(responses + 1);
  request.setWait(wait);

  char text[64];
  auto response = co_await request.send();
  if (!response.ok()) {
    if (response.status() == SystemCallError::kCanceled) {
      online_ = false;
    }

    snprintf(text, sizeof(text), "0x%02x failed with %ld", byte,
             static_cast<long>(response.status()));
    failure_ = text;
    co_return false;
  }

  auto bytes = response.results().getResponse();
  if (!bytes.size() || (bytes[0] != kAcknowledge)) {
    if (bytes.size()) {
      snprintf(text, sizeof(text), "0x%02x was answered 0x%02x", byte, bytes[0]);
    } else {
      snprintf(text, sizeof(text), "0x%02x was not answered", byte);
    }
    failure_ = text;
    co_return false;
  }

  if (answer) {
    answer->assign(bytes.begin() + 1, bytes.end());
  }

  co_return true;
}

base::Async<Port::Received> Port::read(uint32_t count) {
  Received received;
  if (!online_) {
    co_return received;
  }

  auto request = port_->readRequest();
  request.setCount(count);

  auto response = co_await request.send();
  if (!response.ok()) {
    online_ = false;
    co_return received;
  }

  auto data = response.results().getBytes();
  received.bytes.assign(data.begin(), data.end());
  auto times = response.results().getTimes();
  received.times.resize(received.bytes.size());
  for (size_t at = 0; (at < received.times.size()) && (at < times.size()); ++at) {
    received.times[at] = times[static_cast<unsigned>(at)];
  }
  co_return received;
}

void Port::detach() {
  online_ = false;
  if (transport_) {
    transport_->close();
  }
}
} // namespace desktop::ps2
