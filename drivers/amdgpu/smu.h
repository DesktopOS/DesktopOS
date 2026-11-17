/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU system management unit
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "carveout.h"
#include "registers.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace desktop::amdgpu {

// The SMU's mailbox: one message at a time, with an optional argument, answered with a response
// code and, for queries, a value. The handshake is smu10_smumgr.c's: wait for the previous
// response, clear it, write the argument, write the message, and wait for the new response.
class Smu {
public:
  explicit Smu(const Mmio &mmio) : mmio_(mmio) {}

  struct Answer {
    // The SMU's response code, or zero if it gave none in time.
    uint32_t response = 0;
    // The argument register afterwards, where queries leave their result.
    uint32_t value = 0;

    bool ok() const;
  };

  // Sends one message and waits for its answer. An argument is written only when given, as amdgpu
  // does for messages that take none.
  Answer send(uint16_t message, std::optional<uint32_t> argument = std::nullopt) const;

  // Sends one message through the second mailbox, which the display clocks are set through, as
  // rv1_vbios_smu_send_msg_with_param does: clear the response, write the argument in MHz and the
  // message, and wait up to 10 ms for a response. The value is the clock the SMU set.
  Answer sendDisplay(uint16_t message, uint32_t argument) const;

  // Has the SMU copy one of its tables (smu10::kTable*) to `address`, in the GPU's address space,
  // as smu10_copy_table_from_smc does: the address in two halves, then the table's number. The
  // answer is the first that was not OK, or the last.
  Answer copyTable(uint32_t table, uint64_t address) const;

  // A response code as rv_ppsmc.h names it.
  static const char *describe(uint32_t response);

private:
  // Waits for a nonzero response, returning it, or zero after the timeout.
  uint32_t awaitResponse() const;

  const Mmio &mmio_;
};

// A clock's floor and ceiling, in MHz.
struct ClockRange {
  uint32_t floor = 0;
  uint32_t ceiling = 0;
};

// The floors and ceilings amdgpu's automatic performance level gives the SMU
// (smu10_dpm_force_dpm_level with AMD_DPM_FORCED_LEVEL_AUTO), which leave the graphics, data fabric
// and SoC clocks free between their slowest levels and their fastest, and the video engine's
// between amdgpu's two values for it. See Clock limits in the README.
struct ClockLimits {
  ClockRange graphics;
  ClockRange fabric;
  ClockRange soc;
  // Whether the fabric's and SoC's ranges come from the SMU's clock table rather than amdgpu's
  // built-in levels.
  bool fromTable = false;
  // The data fabric's and display controller's levels from the clock table, in MHz, in its order,
  // which is slowest first: what amdgpu's display core chooses the display's clocks among
  // (calculateBandwidth). Empty where the table is not used.
  std::vector<uint32_t> fabricLevels;
  std::vector<uint32_t> displayControllerLevels;

  // The limits for `graphics`, GetMinGfxclkFrequency's and GetMaxGfxclkFrequency's answers, with
  // the fabric's and SoC's ranges from the SMU's clock table, which it copies to `table`, or from
  // amdgpu's built-in levels where it gives none. The fabric's floor is at least `fabricFloor`,
  // what the display needs. Logs the table's levels.
  static ClockLimits read(const Smu &smu, const CarveOutRange &table, ClockRange graphics,
                          uint32_t fabricFloor);

  // Sends them in amdgpu's order: the floors, then the ceilings. Returns how many the SMU did not
  // answer with OK, each logged.
  unsigned apply(const Smu &smu) const;

  // "graphics 200-1200 MHz, fabric 400-1200 MHz, SoC 478-722 MHz", and where those came from.
  std::string describe() const;
};
} // namespace desktop::amdgpu
