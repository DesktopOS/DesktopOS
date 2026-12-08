/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel's power management controller around a suspend to idle
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include "acpica.h"
#include <algorithm>
#include <base/log.h>
#include <cpuid.h>
#include <cstdio>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The controller (PMC) decides whether the platform may enter S0ix once the processor package is in
// its deepest state. Its registers are at the same offsets across many chipsets, but which block
// each counter is for is each chipset's own, so only those named here are used. See
// acpi.md#the-power-management-controller.
namespace desktop::acpi {
namespace {
// Wildcat Lake's processor, family 6.
constexpr unsigned kWildcatLake = 0xd5;

// Where the LPIT's SLP_S0 counter is among the registers, from which the rest are found.
constexpr uint64_t kSleepCounter = 0x193c;

// A bit for each device whose latency limit is ignored, in kLatencies' order.
constexpr uint64_t kIgnoreLatency = 0x1b0c;

// Counters, 32 bits each, of how long each thing S0ix waits for has held it up, in units of 30.5
// us.
constexpr uint64_t kBlockers = 0x2004;

// The latency limit each device last reported (PCI Express's LTR, and its like on the chipset's own
// links): how long it can wait for memory.
struct Latency {
  const char *name;
  uint64_t offset;
};

constexpr Latency kLatencies[] = {
    {"PCIe A", 0x1b60}, {"reserved", 0x1b64}, {"SATA", 0x1b68},   {"Ethernet", 0x1b6c},
    {"xHCI", 0x1b70},   {"PCIe F", 0x1c00},   {"CSME", 0x1b78},   {"SATA 1", 0x1b7c},
    {"PCIe C", 0x1b80}, {"audio", 0x1b84},    {"CNVi", 0x1bf0},   {"LPSS", 0x1b8c},
    {"PCIe D", 0x1b94}, {"PCIe E", 0x1b98},   {"SATA 2", 0x1b90}, {"eSPI", 0x1b9c},
    {"SCC", 0x1ba0},    {"ISH", 0x1ba4},      {"UFS", 0x1bf8},    {"eMMC", 0x1bf4},
    {"WiGig", 0x1bfc},  {"THC 0", 0x1c04},    {"THC 1", 0x1c08},  {"PCIe G", 0x1b74},
    {"ESE", 0x1bac},    {"IOE", 0x1c0c},      {"DMI", 0x1be4},    {"OSSE", 0x1b88},
};
constexpr uint32_t kIgnoreAll = (uint32_t{1} << std::size(kLatencies)) - 1;

// Linux ignores every limit but the management engine's while suspended to idle, since ignoring
// that one kept platforms with an Alder Lake chipset out of the deeper S0ix states.
constexpr uint32_t kManagementEngine = 1u << 6;

// What the blocker counters are for, in order, by the names Linux's intel_pmc_core gives them
// without their _STS, and as it listed them on an XPS 13 DX13260.
constexpr const char *kWildcatLakeBlockers[] = {
    "XHCI_PGD0_PG",
    "SPA_PGD0_PG",
    "GBE_PGD0_PG",
    "P2SB0_PG",
    "LPSS_PGD0_PG",
    "XDCI_PGD0_PG",
    "CSE_PGD0_PG",
    "KVMCC_PGD0_PG",
    "PMT_PGD0_PG",
    "CLINK_PGD0_PG",
    "PTIO_PGD0_PG",
    "USBR0_PGD0_PG",
    "SMT1_PGD0_PG",
    "SMS2_PGD0_PG",
    "SMS1_PGD0_PG",
    "ESE_PGD0_PG",
    "OSSE_SMT1_PGD0_PG",
    "P2SB1_PGD0_PG",
    "UFSX2_PGD0_PG",
    "TAM_PGD0_PG",
    "TBTLSX_PGD0_PG",
    "THC0_PGD0_PG",
    "THC1_PGD0_PG",
    "SPC_PGD0_PG",
    "OSSE_PGD0_PG",
    "Memory",
    "PSF0",
    "PSF6",
    "PSF8",
    "SAF_CFI_LINK",
    "SB",
    "LPSS_VNN_REQ",
    "OSSE_VNN_REQ",
    "ESPISPI_VNN_REQ",
    "NPK_VNN_REQ",
    "EXI_VNN_REQ",
    "OSSE_SMT1_VNN_REQ",
    "P2D_VNN_REQ",
    "GBE_VNN_REQ",
    "SMB_VNN_REQ",
    "CSMERTC_VNN_REQ",
    "ESE_VNN_REQ",
    "CSE_VNN_REQ",
    "ISH_VNN_REQ",
    "SMT1_VNN_REQ",
    "CLINK_VNN_REQ",
    "SMS1_VNN_REQ",
    "SMS2_VNN_REQ",
    "GPIOCOM4_VNN_REQ",
    "GPIOCOM3_VNN_REQ",
    "GPIOCOM1_VNN_REQ",
    "GPIOCOM0_VNN_REQ",
    "DISP_SHIM_VNN_REQ",
    "GPIOCOM5_VNN_REQ",
    "LPSS_D3",
    "XDCI_D3",
    "XHCI_D3",
    "THC0_D3",
    "THC1_D3",
    "AON2_OFF",
    "AON4_OFF",
    "AON5_OFF",
    "MPFPW1_0_PLL_OFF",
    "USB3_PLL_OFF",
    "AON3_SPL_OFF",
    "MPFPW2_0_PLL_OFF",
    "XTAL_AGGR_OFF",
    "SAF_PLL_OFF",
    "SE_TCSS_PLL_OFF",
    "DDI_PLL_OFF",
    "FILTER_PLL_OFF",
    "FABRIC_PLL_OFF",
    "SOC_PLL_OFF",
    "REF_PLL_OFF",
    "IMG_PLL_OFF",
    "PNDE_MET_REQ",
    "VNN_SOC_REQ",
    "D2D_NOC_CFI_QACTIVE_REQ",
    "D2D_NOC_GPSB_QACTIVE_REQ",
    "PLT_GREATER_REQ",
    "ITSS_CLK_SRC_REQ",
    "XDCI_ATTACHED_REQ",
    "D2D_DISP_DDI_QACTIVE_REQ",
    "PRE_WAKE0_REQ",
    "PRE_WAKE1_REQ",
    "PRE_WAKE2_REQ",
    "LPSS_Wake0",
    "LPSS_Wake1",
    "Int_Timer_SS_Wake0",
    "Int_Timer_SS_Wake1",
    "Int_Timer_SS_Wake2",
    "Int_Timer_SS_Wake3",
    "Int_Timer_SS_Wake4",
    "Int_Timer_SS_Wake5",
};

// Which of the chipset's blocks are powered down now, a bit each, set if it is (PPFEAR), eight to a
// byte from here on, and the blocks by the names Linux's intel_pmc_core gives them.
constexpr uint64_t kPowerGating = 0x1d90;
constexpr const char *kWildcatLakeBlocks[] = {
    "PMC_0",     "FUSE_OSSE", "ESPISPI", "XHCI",      "SPA",        "RSVD",      "MPFPW2",
    "GBE",       "SBR16B21",  "SBR16B5", "SBR8B1",    "SBR8B0",     "P2SB0",     "D2D_DISP_1",
    "LPSS",      "LPC",       "SMB",     "ISH",       "DBG_SBR16B", "NPK_0",     "D2D_NOC_1",
    "FIA_P",     "FUSE",      "DBG_PSF", "DISP_PGA1", "XDCI",       "EXI",       "CSE",
    "KVMCC",     "PMT",       "CLINK",   "PTIO",      "USBR0",      "SBR16B22",  "SMT1",
    "MPFPW1",    "SMS2",      "SMS1",    "CSMERTC",   "CSMEPSF",    "D2D_NOC_0", "ESE",
    "FIACPCB_P", "RSVD",      "SBR8B2",  "OSSE_SMT1", "D2D_DISP",   "P2SB1",     "U3FPW1",
    "SBR16B3",   "PSF4",      "CNVI",    "UFSX2",     "ENDBG",      "DBC",       "SBRG",
    "RSVD",      "NPK1",      "SBR16B7", "SBR16B4",   "FIA_XG",     "PSF6",      "UFSPW1",
    "FIA_U",     "PSF8",      "PSF0",    "RSVD",      "FIACPCB_U",  "TAM",       "SBR16B0",
    "TBTLSX",    "THC0",      "THC1",    "PMC_1",     "FIACPCB_XG", "TCSS",      "DISP_PGA",
    "SBR16B20",  "SBR8B20",   "DBG_SBR", "SPC",       "ACE_0",      "ACE_1",     "ACE_2",
    "ACE_3",     "ACE_4",     "ACE_5",   "ACE_6",     "ACE_7",      "ACE_8",     "ACE_9",
    "ACE_10",    "SBR16B2",   "SBR8B4",  "OSSE",      "SBR16B1",
};
static_assert(std::size(kWildcatLakeBlocks) % 32 == 0);

bool onWildcatLake() {
  unsigned eax = 0, ebx = 0, ecx = 0, edx = 0;
  if (!__get_cpuid(1, &eax, &ebx, &ecx, &edx)) {
    return false;
  }
  auto family = (eax >> 8) & 0xf;
  auto model = ((eax >> 4) & 0xf) | ((eax >> 12) & 0xf0);
  return (family == 6) && (model == kWildcatLake);
}

uint32_t read(uint64_t address) {
  UINT64 value = 0;
  (void)AcpiOsReadMemory(address, &value, 32);
  return static_cast<uint32_t>(value);
}

// Logs `names` after `what`, on as many lines as base::kMaxLogLength needs, or nothing if empty.
void logList(const char *what, const std::vector<std::string> &names) {
  std::string line;
  for (const auto &name : names) {
    if (line.size() + name.size() > base::kMaxLogLength - 128) {
      base::logInfo("%s: %s.", what, line.c_str());
      line.clear();
    }
    line += (line.empty() ? "" : ", ") + name;
  }
  if (!line.empty()) {
    base::logInfo("%s: %s.", what, line.c_str());
  }
}

// Half of a latency register: the value in bits 9:0, its unit in bits 12:10 as 32^n ns, and in bit
// 15 whether there is a limit at all. In nanoseconds, or nothing.
constexpr std::optional<uint64_t> latency(uint32_t half) {
  auto scale = (half >> 10) & 7;
  if (!(half & (1u << 15)) || (scale > 5)) {
    return std::nullopt;
  }
  return uint64_t{half & 0x3ff} << (5 * scale);
}

// What Linux read from the XPS 13's SSD and CSME.
static_assert(latency(0x8c9b) == 5079040);
static_assert(latency(0x88ff) == 261120);
static_assert(!latency(0x13ff));
} // namespace

PlatformSleep::PlatformSleep(uint64_t sleepCounter) {
  if (((sleepCounter & 0xffff) == kSleepCounter) && onWildcatLake()) {
    base_ = sleepCounter - kSleepCounter;
  }
}

void PlatformSleep::begin() {
  if (!base_) {
    return;
  }

  std::string limits;
  for (const auto &device : kLatencies) {
    auto value = read(base_ + device.offset);
    auto snooped = latency(value & 0xffff);
    auto other = latency(value >> 16);
    if (!snooped && !other) {
      continue;
    }
    auto least = std::min(snooped.value_or(~uint64_t{0}), other.value_or(~uint64_t{0}));
    char text[48];
    snprintf(text, sizeof(text), "%s%s %llu us", limits.empty() ? "" : ", ", device.name,
             static_cast<unsigned long long>(least / 1000));
    limits += text;
  }
  base::logInfo("Latency limits before sleeping: %s.", limits.empty() ? "none" : limits.c_str());

  ignored_ = read(base_ + kIgnoreLatency);
  (void)AcpiOsWriteMemory(base_ + kIgnoreLatency, (ignored_ | kIgnoreAll) & ~kManagementEngine, 32);

  for (size_t i = 0; i < std::size(kWildcatLakeBlockers); ++i) {
    before_.push_back(read(base_ + kBlockers + 4 * i));
  }
}

std::vector<std::string> PlatformSleep::powered() const {
  std::vector<std::string> names;
  for (size_t i = 0; i < std::size(kWildcatLakeBlocks); i += 32) {
    auto off = read(base_ + kPowerGating + i / 8);
    for (size_t bit = 0; bit < 32; ++bit) {
      if (!(off & (1u << bit)) && (kWildcatLakeBlocks[i + bit] != std::string_view("RSVD"))) {
        names.push_back(kWildcatLakeBlocks[i + bit]);
      }
    }
  }
  return names;
}

void PlatformSleep::sleeping() {
  if (!base_) {
    return;
  }
  powered_ = powered();
  logList("Chipset blocks powered before sleeping", powered_);
}

void PlatformSleep::woke() {
  if (!base_) {
    return;
  }
  auto now = powered();
  std::vector<std::string> changed;
  for (const auto &name : now) {
    if (std::find(powered_.begin(), powered_.end(), name) == powered_.end()) {
      changed.push_back(name + " on");
    }
  }
  for (const auto &name : powered_) {
    if (std::find(now.begin(), now.end(), name) == now.end()) {
      changed.push_back(name + " off");
    }
  }
  logList("Chipset blocks changed on waking", changed);
  powered_.clear();
}

void PlatformSleep::end(uint64_t sleptMicroseconds) {
  if (!base_) {
    return;
  }

  (void)AcpiOsWriteMemory(base_ + kIgnoreLatency, ignored_, 32);

  // Those that blocked throughout, then those that did for part of it, with their shares.
  std::vector<std::string> throughout, partly;
  for (size_t i = 0; (i < before_.size()) && sleptMicroseconds; ++i) {
    auto ticks = read(base_ + kBlockers + 4 * i) - before_[i];
    auto percent = uint64_t{ticks} * 61 / 2 * 100 / sleptMicroseconds;
    if (percent >= 95) {
      throughout.push_back(kWildcatLakeBlockers[i]);
    } else if (percent) {
      partly.push_back(std::string(kWildcatLakeBlockers[i]) + " " + std::to_string(percent) + "%");
    }
  }
  before_.clear();
  logList("S0ix blocked throughout by", throughout);
  logList("S0ix blocked for part of the sleep by", partly);
}
} // namespace desktop::acpi
