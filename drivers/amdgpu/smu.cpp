/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU system management unit
 *   Desktop Drivers
 **********************************************************/
#include "smu.h"

#include "dcn.h"

#include <chrono>

namespace desktop::amdgpu {
namespace {

// amdgpu's limit for every register wait (AMDGPU_MAX_USEC_TIMEOUT). On a Ryzen 5 PRO 3500U under
// Linux, each of the SMU's answers during init took well under a millisecond.
constexpr auto kResponseTimeout = std::chrono::milliseconds(100);

// rv1_smu_wait_for_response's limit: 1000 polls 10 us apart.
constexpr auto kDisplayResponseTimeout = std::chrono::milliseconds(10);

void relax() { asm volatile("pause"); }
} // namespace

bool Smu::Answer::ok() const { return response == smu10::kResultOk; }

uint32_t Smu::awaitResponse() const {
  auto deadline = std::chrono::steady_clock::now() + kResponseTimeout;
  for (;;) {
    auto response = mmio_.read(kMp1C2pMsg90);
    if (response) {
      return response;
    }

    if (std::chrono::steady_clock::now() >= deadline) {
      return 0;
    }

    relax();
  }
}

Smu::Answer Smu::send(uint16_t message, std::optional<uint32_t> argument) const {
  Answer answer;

  // The previous message's response. Zero after the wait means a message is still outstanding,
  // from firmware or an earlier timed-out call, or that none was ever sent, as after waking; like
  // smu10_send_msg_to_smc, this sends anyway, since waiting longer would not change it.
  (void)awaitResponse();

  mmio_.write(kMp1C2pMsg90, 0);
  if (argument) {
    mmio_.write(kMp1C2pMsg82, *argument);
  }
  mmio_.write(kMp1C2pMsg66, message);

  answer.response = awaitResponse();
  answer.value = mmio_.read(kMp1C2pMsg82);
  return answer;
}

Smu::Answer Smu::sendDisplay(uint16_t message, uint32_t argument) const {
  mmio_.write(kMp1C2pMsg91, 0);
  mmio_.write(kMp1C2pMsg83, argument);
  mmio_.write(kMp1C2pMsg67, message);

  Answer answer;
  auto deadline = std::chrono::steady_clock::now() + kDisplayResponseTimeout;
  while (!(answer.response = mmio_.read(kMp1C2pMsg91)) &&
         (std::chrono::steady_clock::now() < deadline)) {
    relax();
  }
  answer.value = mmio_.read(kMp1C2pMsg83);
  return answer;
}

const char *Smu::describe(uint32_t response) {
  switch (response) {
  case 0:
    return "no response";
  case smu10::kResultOk:
    return "OK";
  case smu10::kResultFailed:
    return "failed";
  case smu10::kResultUnknownCommand:
    return "unknown command";
  case smu10::kResultRejectedPrerequisite:
    return "rejected: prerequisite not met";
  case smu10::kResultRejectedBusy:
    return "rejected: busy";
  default:
    return "unrecognized response";
  }
}
} // namespace desktop::amdgpu
