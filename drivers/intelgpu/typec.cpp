/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel Type-C ports
 *   Desktop Drivers
 **********************************************************/
#include "typec.h"

#include "wait.h"

#include <base/log.h>
#include <chrono>

namespace desktop::intel_gpu {
using namespace std::chrono_literals;
using namespace reg;

bool TypeCPort::live() const { return mmio_.read(kPicaInterrupt) & typeCHotplug(index_); }

bool TypeCPort::owned() const { return mmio_.read(port_.block + kPortBuffer1) & kPhyOwnership; }

// xelpdp_tc_power_request_wa and __xelpdp_tc_phy_enable_tcss_power.
base::Async<bool> TypeCPort::requestPower(bool on) {
  auto idle = [this] {
    return pollFor(executor_, mmio_, kTypeCMailboxCommand, kTypeCMailboxBusy, 0, 10ms, 100us);
  };
  if (co_await idle()) {
    mmio_.write(kTypeCMailboxData, on ? 1 : 0);
    mmio_.write(kTypeCMailboxCommand, kTypeCMailboxBusy | kTypeCMailboxPower);
    if (!co_await idle()) {
      base::logWarning("Type-C port %u: the subsystem did not take word of a power request.",
                       index_ + 1);
    }
  } else {
    base::logWarning("Type-C port %u: the subsystem's mailbox stayed busy.", index_ + 1);
  }
  mmio_.modify(port_.block + kPortBuffer1, on ? 0 : kTypeCPowerRequest,
               on ? kTypeCPowerRequest : 0);
  co_return true;
}

base::Async<bool> TypeCPort::awaitPower(bool on) {
  return pollFor(executor_, mmio_, port_.block + kPortBuffer1, kTypeCPowerState,
                 on ? kTypeCPowerState : 0, 5ms, 200us);
}

// xelpdp_tc_phy_connect, and mtl_port_buf_ctl_io_selection for a link that is not Thunderbolt's.
base::Async<bool> TypeCPort::connect() {
  if (connected()) {
    co_return true;
  }
  if (!live()) {
    co_return false;
  }
  // Ready, with a register that reads all ones, as one without power does, not taken for it.
  constexpr uint32_t kGone = ~0u;
  const auto status = kTypeCStatus + 4 * index_;
  co_await requestPower(true);
  auto ready = co_await pollFor(executor_, mmio_, status, kTypeCReady, kTypeCReady, 500ms, 500us) &&
               (mmio_.read(status) != kGone);
  if (!ready || !co_await awaitPower(true)) {
    base::logError("Type-C port %u's PHY was not given to the display: %s (status %08x).",
                   index_ + 1, ready ? "its power did not come on" : "it did not become ready",
                   mmio_.read(status));
    co_await requestPower(false);
    (void)co_await awaitPower(false);
    co_return false;
  }
  mmio_.modify(port_.block + kPortBuffer1, kIoSelectThunderbolt, kPhyOwnership);

  // mtl_get_max_lane_count: pin assignment D's two lanes, and four for C and E. None where the
  // display has gone meanwhile.
  constexpr uint32_t kPinAssignmentD = 4;
  auto pins = (mmio_.read(status) >> kPinAssignmentShift) & kPinAssignmentMask;
  lanes_ = !pins ? 0 : (pins == kPinAssignmentD) ? 2 : 4;
  if (!lanes_ || !live()) {
    co_await disconnect();
    co_return false;
  }
  co_return true;
}

// xelpdp_tc_phy_disconnect.
base::Async<bool> TypeCPort::disconnect() {
  lanes_ = 0;
  mmio_.modify(port_.block + kPortBuffer1, kPhyOwnership, 0);
  co_await requestPower(false);
  if (!co_await awaitPower(false)) {
    base::logWarning("Type-C port %u's PHY kept its power.", index_ + 1);
  }
  co_return true;
}
} // namespace desktop::intel_gpu
