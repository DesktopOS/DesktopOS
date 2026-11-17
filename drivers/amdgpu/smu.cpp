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

#include <algorithm>
#include <base/log.h>
#include <chrono>

namespace desktop::amdgpu {
namespace {

// amdgpu's limit for every register wait (AMDGPU_MAX_USEC_TIMEOUT). On a Ryzen 5 PRO 3500U under
// Linux, each of the SMU's answers during init took well under a millisecond.
constexpr auto kResponseTimeout = std::chrono::milliseconds(100);

// rv1_smu_wait_for_response's limit: 1000 polls 10 us apart.
constexpr auto kDisplayResponseTimeout = std::chrono::milliseconds(10);

void relax() { asm volatile("pause"); }

// The SMU's clock table (smu10_driver_if.h's DpmClocks_t): each clock's levels, as a frequency in
// MHz and a voltage.
struct DpmClock {
  uint32_t frequency;
  uint32_t voltage;
};
struct DpmClocks {
  DpmClock dcef[4];
  DpmClock soc[8];
  DpmClock fabric[4];
  DpmClock memory[4];
};
static_assert(sizeof(DpmClocks) == 160);

// amdgpu's built-in levels for when the SMU's table is empty (smu10_hwmgr.c's VddSocClk and
// VddFClk): the slowest and the fastest.
constexpr ClockRange kBuiltInSoc = {478, 722};
constexpr ClockRange kBuiltInFabric = {400, 1200};

// The slowest and fastest of a clock's levels, leaving out empty ones; zeros if all are. amdgpu
// takes the first level and the last, which are these where the levels are in order and full.
template <size_t N> ClockRange levelRange(const DpmClock (&levels)[N]) {
  ClockRange range;
  for (const auto &level : levels) {
    if (level.frequency) {
      range.floor = range.floor ? std::min(range.floor, level.frequency) : level.frequency;
      range.ceiling = std::max(range.ceiling, level.frequency);
    }
  }
  return range;
}

// A clock's levels as "400/933/1067/1200".
template <size_t N> std::string levelList(const DpmClock (&levels)[N]) {
  std::string text;
  for (const auto &level : levels) {
    if (!text.empty()) {
      text += '/';
    }
    text += std::to_string(level.frequency);
  }
  return text;
}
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

Smu::Answer Smu::copyTable(uint32_t table, uint64_t address) const {
  auto answer = send(smu10::kSetDriverDramAddrHigh, static_cast<uint32_t>(address >> 32));
  if (answer.ok()) {
    answer = send(smu10::kSetDriverDramAddrLow, static_cast<uint32_t>(address));
  }
  if (answer.ok()) {
    answer = send(smu10::kTransferTableSmu2Dram, table);
  }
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

ClockLimits ClockLimits::read(const Smu &smu, const CarveOutRange &table, ClockRange graphics,
                              uint32_t fabricFloor) {
  ClockLimits limits;
  limits.graphics = graphics;
  limits.fabric = kBuiltInFabric;
  limits.soc = kBuiltInSoc;

  // Cleared first, so a table the SMU did not write reads as empty.
  for (size_t offset = 0; offset < sizeof(DpmClocks); offset += 4) {
    write32(table.cpu + offset, 0);
  }
  publish();
  auto answer = smu.copyTable(smu10::kTableDpmClocks, table.gpu);
  DpmClocks clocks = {};
  auto *words = reinterpret_cast<uint32_t *>(&clocks);
  for (size_t index = 0; index < sizeof(DpmClocks) / 4; ++index) {
    words[index] = read32(table.cpu + index * 4);
  }

  auto fabric = levelRange(clocks.fabric);
  auto soc = levelRange(clocks.soc);
  if (!answer.ok()) {
    base::logWarning("The SMU answered the copy of its clock table with %s (%x); using amdgpu's "
                     "built-in levels.",
                     Smu::describe(answer.response), answer.response);
  } else if (!clocks.dcef[0].frequency || !fabric.floor || !soc.floor) {
    // amdgpu's test for a table the SMU filled is the first display controller level alone.
    base::logWarning("The SMU's clock table came back empty; using amdgpu's built-in levels.");
  } else {
    limits.fabric = fabric;
    limits.soc = soc;
    limits.fromTable = true;
    for (const auto &level : clocks.fabric) {
      limits.fabricLevels.push_back(level.frequency);
    }
    for (const auto &level : clocks.dcef) {
      limits.displayControllerLevels.push_back(level.frequency);
    }
  }
  base::logInfo("The SMU's clock levels in MHz: fabric %s, SoC %s, memory %s, display controller "
                "%s.",
                levelList(clocks.fabric).c_str(), levelList(clocks.soc).c_str(),
                levelList(clocks.memory).c_str(), levelList(clocks.dcef).c_str());

  limits.fabric.floor = std::max(limits.fabric.floor, fabricFloor);
  return limits;
}

unsigned ClockLimits::apply(const Smu &smu) const {
  struct Limit {
    const char *name;
    uint16_t message;
    uint32_t argument;
  };
  const Limit limits[] = {
      {"SetHardMinGfxClk", smu10::kSetHardMinGfxClk, graphics.floor},
      {"SetHardMinFclkByFreq", smu10::kSetHardMinFclkByFreq, fabric.floor},
      {"SetHardMinSocclkByFreq", smu10::kSetHardMinSocclkByFreq, soc.floor},
      {"SetHardMinVcn", smu10::kSetHardMinVcn, smu10::kVcnClocksLowest},
      {"SetSoftMaxGfxClk", smu10::kSetSoftMaxGfxClk, graphics.ceiling},
      {"SetSoftMaxFclkByFreq", smu10::kSetSoftMaxFclkByFreq, fabric.ceiling},
      {"SetSoftMaxSocclkByFreq", smu10::kSetSoftMaxSocclkByFreq, soc.ceiling},
      {"SetSoftMaxVcn", smu10::kSetSoftMaxVcn, smu10::kVcnClocksAutomatic},
  };

  unsigned refused = 0;
  for (const auto &limit : limits) {
    auto answer = smu.send(limit.message, limit.argument);
    if (!answer.ok()) {
      base::logWarning("The SMU answered %s (%x) with %s (%x).", limit.name, limit.argument,
                       Smu::describe(answer.response), answer.response);
      ++refused;
    }
  }
  return refused;
}

std::string ClockLimits::describe() const {
  auto range = [](const char *name, ClockRange clock) {
    return std::string(name) + ' ' + std::to_string(clock.floor) + '-' +
           std::to_string(clock.ceiling) + " MHz";
  };
  return range("graphics", graphics) + ", " + range("fabric", fabric) + ", " + range("SoC", soc) +
         (fromTable ? ", from the SMU's levels" : ", from amdgpu's built-in levels");
}
} // namespace desktop::amdgpu
