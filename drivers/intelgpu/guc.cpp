/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The GuC
 *   Desktop Drivers
 **********************************************************/
#include "guc.h"

#include <atomic>
#include <base/clock.h>
#include <base/log.h>
#include <cstddef>
#include <cstring>

namespace desktop::intel_gpu {
namespace {
using namespace std::chrono_literals;

// Where the code goes in the WOPCM: below 8 KiB is the GuC's stack.
constexpr uint32_t kLoadOffset = 0x2000;
// xe's limits: the DMA, the GuC's start (GUC_LOAD_TIMEOUT_SEC), a message's answer, and a busy
// GuC's final answer.
constexpr auto kDmaTimeout = 100ms;
constexpr auto kLoadTimeout = 3s;
constexpr auto kLoadPeriod = 10ms;
constexpr auto kReplyTimeout = 50ms;
constexpr auto kBusyTimeout = 2s;
// How many times a message the GuC asks to be sent again is sent before giving up.
constexpr unsigned kRetries = 8;
// The MOCS index the GuC's own accesses use on Xe2 and later (gt->mocs.uc_index).
constexpr unsigned kUcMocsIndex = 3;

const char *bootromProblem(unsigned bootrom) {
  switch (bootrom) {
  case 0x13:
    return "no key found for the firmware's signature";
  case 0x2b:
    return "the production part check failed";
  case 0x50:
    return "the firmware's signature did not verify";
  case 0x73:
    return "PAVPC failed";
  case 0x74:
    return "the WOPCM was refused";
  case 0x75:
    return "the load location was refused";
  case 0x77:
    return "the jump to the firmware failed";
  case 0x79:
    return "the RC6 context configuration failed";
  case 0x7a:
    return "the MPU map is incorrect";
  case 0x7e:
    return "the boot ROM took an exception";
  default:
    return nullptr;
  }
}

const char *ukernelProblem(unsigned ukernel) {
  switch (ukernel) {
  case 0x02:
    return "the firmware was built for another device";
  case 0x03:
    return "a preproduction firmware on a production part";
  case 0x04:
    return "the device ID names another GuC type";
  case 0x07:
    return "the hardware configuration table failed";
  case 0x08:
    return "the boot ROM's version does not match";
  case 0x60:
    return "the DPC failed";
  case 0x70:
    return "the firmware took an exception";
  case 0x71:
    return "the parameters or ADS are invalid";
  case 0x73:
    return "the MPU data is invalid";
  case 0x74:
    return "a register in a save/restore list is invalid";
  case 0x75:
    return "a workaround KLV is invalid";
  case 0x76:
    return "a feature flag is invalid";
  default:
    return nullptr;
  }
}
} // namespace

bool Guc::allocate() {
  AdsLayout layout(firmware_.privateDataSize);
  log_ = memory_.allocate(guc::kLogSize, "GuC log");
  ads_ = memory_.allocate(layout.size, "GuC ADS");
  ctb_ = memory_.allocate(kCtbSize, "GuC command transport buffers");
  return log_ && ads_ && ctb_;
}

// xe_wopcm_init on a machine whose firmware locked the GuC's part of the WOPCM, as the XPS 13's
// does; the driver does not partition it itself.
bool Guc::checkWopcm() {
  auto offset = gt_.read(gt::kGucWopcmOffset);
  auto size = gt_.read(gt::kGucWopcmSize);
  auto base = offset & gt::kGucWopcmOffsetMask;
  auto bytes = size & gt::kGucWopcmSizeMask;
  if (!(size & gt::kGucWopcmLocked) || !(offset & gt::kGucWopcmOffsetValid)) {
    base::logError("%s: the GuC's WOPCM is not locked (offset %08x, size %08x), and the driver "
                   "does not partition it.",
                   gt_.name(), offset, size);
    return false;
  }
  if (kLoadOffset + firmware_.transferSize() > bytes) {
    base::logError("%s: the GuC's firmware (%u bytes) does not fit its WOPCM [%uK, %uK).",
                   gt_.name(), firmware_.transferSize(), base >> 10, bytes >> 10);
    return false;
  }
  base::logInfo("%s: the GuC's WOPCM is locked at [%uK, %uK).", gt_.name(), base >> 10,
                bytes >> 10);
  return true;
}

// xe_guc_ads_populate_minimal: policies, no engines, the doorbells, and where its parts are.
void Guc::populateMinimalAds() {
  AdsLayout layout(firmware_.privateDataSize);
  std::memset(ads_->bytes(), 0, ads_->size());
  auto *blob = ads_->at<guc::AdsBlob>(0);
  blob->policies.dpcPromoteTime = guc::kPolicyDpcPromoteMicroseconds;
  blob->policies.maxWorkItems = guc::kPolicyMaxWorkItems;
  blob->policies.globalFlags = 0;
  blob->policies.isValid = 1;
  std::memset(blob->systemInfo.mappingTable, guc::kInstancesPerClass,
              sizeof(blob->systemInfo.mappingTable));
  blob->systemInfo.genericGtSysinfo[guc::kSysinfoDoorbellsPerSqidi] =
      gt::doorbellsPerSqidi(gt_.read(gt::kDistDoorbellsPopulated)) + 1;
  auto base = ads_->ggtt();
  blob->ads.schedulerPolicies = base + static_cast<uint32_t>(offsetof(guc::AdsBlob, policies));
  blob->ads.gtSystemInfo = base + static_cast<uint32_t>(offsetof(guc::AdsBlob, systemInfo));
  blob->ads.privateData = base + static_cast<uint32_t>(layout.privateData);
}

// xe_guc_pc_raise_unslice: the GT at its fused maximum while the GuC starts, asked for in manual
// control, which is then given back.
base::Async<bool> Guc::raiseFrequency() {
  auto cap = gt_.read(gt_.media() ? gt::kMediaRpStateCap : gt::kRpStateCap);
  rp0_ = gt::rp0(cap);
  gt_.write(gt::kRpControl, gt::kRpSwControlEnable);
  gt_.write(gt::kRpnSwReq, gt::requestRatio(rp0_));
  co_await gt_.sleep(200us);
  gt_.write(gt::kRpControl, 0);
  co_return true;
}

void Guc::writeParameters(const GucParameters &parameters) {
  auto values = parameters.values();
  gt_.write(gt::softScratch(0), 0);
  for (unsigned index = 0; index < values.size(); ++index) {
    gt_.write(gt::softScratch(1 + index), values[index]);
  }
}

// guc_prepare_xfer, guc_xfer_rsa and uc_fw_xfer: the shim, doorbells, ARAT interrupts, where the
// signature is, and the DMA of the header and code into the WOPCM at 8 KiB.
base::Async<bool> Guc::transfer() {
  gt_.write(gt::kGucShimControl, gt::kGucEnableReadCacheLogic | gt::kGucEnableReadCacheForSram |
                                     gt::kGucEnableReadCacheForWopcm |
                                     gt::kGucEnableMiaClockGating | gt::gucMocsIndex(kUcMocsIndex));
  gt_.write(gt::kGtPmConfig, gt::kGtDoorbellEnable);
  gt_.modify(gt::kPmInterruptMask, gt::kAratExpiredMask, 0);
  gt_.write(gt::uosRsaScratch(0), image_.ggtt() + firmware_.signatureOffset());

  gt_.write(gt::kDmaAddress0Low, image_.ggtt());
  gt_.write(gt::kDmaAddress0High, gt::kDmaSpaceGgtt);
  gt_.write(gt::kDmaAddress1Low, kLoadOffset);
  gt_.write(gt::kDmaAddress1High, gt::kDmaSpaceWopcm);
  gt_.write(gt::kDmaCopySize, firmware_.transferSize());
  gt_.write(gt::kDmaControl, gt::maskedEnable(gt::kDmaUosMove | gt::kDmaStart));
  uint32_t control = 0;
  auto done = co_await gt_.poll(gt::kDmaControl, gt::kDmaStart, 0, kDmaTimeout, 1ms, &control);
  gt_.write(gt::kDmaControl, gt::maskedDisable(gt::kDmaUosMove));
  if (!done) {
    base::logError("%s: the DMA of the GuC's firmware did not finish (DMA_CTRL %08x).", gt_.name(),
                   control);
    co_return false;
  }
  co_return true;
}

void Guc::logLoadFailure(uint32_t status) {
  auto bootrom = gt::gucBootrom(status);
  auto ukernel = gt::gucUkernel(status);
  base::logError("%s: the GuC did not start: status %08x (in reset %u, boot ROM %02x, microkernel "
                 "%02x, MIA %x, authentication %x).",
                 gt_.name(), status, status & gt::kGucMiaInReset, bootrom, ukernel,
                 gt::gucMia(status), gt::gucAuth(status));
  if (auto *problem = bootromProblem(bootrom)) {
    base::logError("%s: the GuC's boot ROM says %s%s.", gt_.name(), problem,
                   (bootrom == 0x13)
                       ? (" (header " + std::to_string(gt_.read(gt::kGucHeaderInfo)) + ")").c_str()
                       : "");
  }
  if (auto *problem = ukernelProblem(ukernel)) {
    base::logError("%s: the GuC says %s.", gt_.name(), problem);
  }
  if (ukernel == guc::kLoadException) {
    base::logError("%s: the GuC's exception was at %08x.", gt_.name(),
                   gt_.read(gt::softScratch(13)));
  }
}

// guc_wait_ucode: GUC_STATUS every 10 ms until the microkernel says it is ready or either it or
// the boot ROM reaches a state it does not leave.
base::Async<bool> Guc::waitForReady() {
  auto start = base::MonotonicClock::now();
  auto before = gt::ratioMhz(gt::actualRatio(gt_.read(gt::kActualFrequency)));
  uint32_t status = 0;
  while (true) {
    status = gt_.read(gt::kGucStatus);
    auto ukernel = gt::gucUkernel(status);
    if (ukernel == guc::kLoadReady) {
      break;
    }
    if (ukernelProblem(ukernel) || bootromProblem(gt::gucBootrom(status)) ||
        (base::MonotonicClock::now() - start > kLoadTimeout)) {
      logLoadFailure(status);
      co_return false;
    }
    co_await gt_.sleep(kLoadPeriod);
  }
  auto took =
      std::chrono::duration_cast<std::chrono::milliseconds>(base::MonotonicClock::now() - start);
  base::logInfo("%s: the GuC started in %lld ms at %u MHz (asked for %u, %u before); status %08x.",
                gt_.name(), static_cast<long long>(took.count()),
                gt::ratioMhz(gt::actualRatio(gt_.read(gt::kActualFrequency))), gt::ratioMhz(rp0_),
                before, status);
  co_return true;
}

base::Async<bool> Guc::loadMinimal() {
  if (!checkWopcm()) {
    co_return false;
  }
  auto status = gt_.read(gt::kGucStatus);
  if (!(status & gt::kGucMiaInReset)) {
    // Something started the GuC already: this driver before it restarted. Reset it, as
    // xe_guc_reset does before every load but the first.
    base::logInfo("%s: the GuC is running (status %08x); resetting it.", gt_.name(), status);
    gt_.write(gt::kGdrst, gt::kGdrstGuc);
    uint32_t gdrst = 0;
    if (!(co_await gt_.poll(gt::kGdrst, gt::kGdrstGuc, 0, 5ms, 1ms, &gdrst)) ||
        !(gt_.read(gt::kGucStatus) & gt::kGucMiaInReset)) {
      base::logError("%s: the GuC did not reset (GDRST %08x, status %08x).", gt_.name(), gdrst,
                     gt_.read(gt::kGucStatus));
      co_return false;
    }
  }
  populateMinimalAds();
  co_await raiseFrequency();
  GucParameters parameters{.logAddress = log_->ggtt(),
                           .adsAddress = ads_->ggtt(),
                           .deviceId = deviceId_,
                           .revision = revision_};
  writeParameters(parameters);
  std::atomic_thread_fence(std::memory_order_seq_cst);
  if (!(co_await transfer())) {
    co_return false;
  }
  co_return co_await waitForReady();
}

base::Async<std::optional<uint32_t>> Guc::send(std::span<const uint32_t> request,
                                               std::array<uint32_t, 4> *response) {
  auto flag = [this](unsigned n) { return gt_.media() ? gt::mediaSwFlag(n) : gt::swFlag(n); };
  auto doorbell = gt_.media() ? gt::kMediaGucHostInterrupt : gt::kGucHostInterrupt;
  auto action = guc::hxgAction(request[0]);
  for (unsigned attempt = 0; attempt <= kRetries; ++attempt) {
    for (unsigned index = 0; index < request.size(); ++index) {
      gt_.write(flag(index), request[index]);
    }
    (void)gt_.read(flag(gt::kSwFlagCount - 1));
    gt_.write(doorbell, 0);

    uint32_t header = 0;
    if (!(co_await gt_.poll(flag(0), 1u << 31, 1u << 31, kReplyTimeout, 1ms, &header))) {
      base::logError("%s: the GuC did not answer message %04x (%08x).", gt_.name(), action, header);
      co_return std::nullopt;
    }
    if (guc::hxgType(header) == guc::kTypeBusy) {
      // Success and failure differ in one bit, so a busy answer's change is seen in the others.
      constexpr uint32_t kAnswered = (guc::kTypeSuccess & guc::kTypeFailure) << 28;
      if (!(co_await gt_.poll(flag(0), kAnswered, kAnswered, kBusyTimeout, 1ms, &header))) {
        base::logError("%s: the GuC stayed busy with message %04x (%08x).", gt_.name(), action,
                       header);
        co_return std::nullopt;
      }
    }
    if (guc::hxgType(header) == guc::kTypeRetry) {
      co_await gt_.sleep(std::chrono::milliseconds(1u << attempt));
      continue;
    }
    if (guc::hxgType(header) == guc::kTypeFailure) {
      base::logError("%s: the GuC refused message %04x with error %x (hint %x).", gt_.name(),
                     action, guc::failureError(header), guc::failureHint(header));
      co_return std::nullopt;
    }
    if ((guc::hxgOrigin(header) != guc::kOriginGuc) ||
        (guc::hxgType(header) != guc::kTypeSuccess)) {
      base::logError("%s: the GuC answered message %04x with %08x.", gt_.name(), action, header);
      co_return std::nullopt;
    }
    if (response) {
      for (unsigned index = 0; index < response->size(); ++index) {
        (*response)[index] = gt_.read(flag(index));
      }
    }
    co_return guc::hxgData0(header);
  }
  base::logError("%s: the GuC asked for message %04x again %u times.", gt_.name(), action,
                 kRetries);
  co_return std::nullopt;
}

base::Async<bool> Guc::readHwconfig() {
  uint32_t query[] = {guc::request(guc::kActionGetHwconfig), 0, 0, 0};
  auto size = co_await send(query);
  if (!size || !*size) {
    base::logError("%s: the GuC gave no hardware configuration table.", gt_.name());
    co_return false;
  }
  hwconfigBuffer_ = memory_.allocate(*size, "hardware configuration table");
  if (!hwconfigBuffer_) {
    co_return false;
  }
  uint32_t copy[] = {guc::request(guc::kActionGetHwconfig), hwconfigBuffer_->ggtt(), 0, *size};
  if (!(co_await send(copy))) {
    co_return false;
  }
  std::atomic_thread_fence(std::memory_order_seq_cst);
  hwconfig_.resize(*size / 4);
  std::memcpy(hwconfig_.data(), hwconfigBuffer_->bytes(), hwconfig_.size() * 4);
  auto entries = parseHwconfig(hwconfig_);
  if (!entries) {
    base::logError("%s: the GuC's hardware configuration table (%u bytes) does not parse.",
                   gt_.name(), *size);
    co_return false;
  }
  std::string text;
  for (const auto &entry : *entries) {
    text += " [" + std::to_string(entry.key) + "]=";
    for (size_t index = 0; index < entry.values.size(); ++index) {
      text += (index ? "," : "") + std::to_string(entry.values[index]);
    }
  }
  base::logInfo("%s: the GuC's hardware configuration, %zu attributes:%s", gt_.name(),
                entries->size(), text.c_str());
  co_return true;
}

// guc_self_cfg: one KLV over the message registers, which the GuC acknowledges by counting it.
base::Async<bool> Guc::selfConfig(uint16_t key, uint16_t length, uint64_t value) {
  uint32_t message[] = {guc::request(guc::kActionSelfConfig), guc::klv(key, length),
                        static_cast<uint32_t>(value), static_cast<uint32_t>(value >> 32)};
  auto taken = co_await send(message);
  if (!taken) {
    co_return false;
  }
  if (*taken != 1) {
    base::logError("%s: the GuC took %u of self-configuration key %04x.", gt_.name(), *taken, key);
    co_return false;
  }
  co_return true;
}

base::Async<bool> Guc::enableCommunication() {
  std::memset(ctb_->bytes(), 0, kCtbSize);
  std::atomic_thread_fence(std::memory_order_seq_cst);
  auto base = ctb_->ggtt();
  if (!(co_await selfConfig(guc::kKeyH2gCtbDescriptor, 2, base + kH2gDescriptor)) ||
      !(co_await selfConfig(guc::kKeyH2gCtbAddress, 2, base + kH2gRing)) ||
      !(co_await selfConfig(guc::kKeyH2gCtbSize, 1, kH2gRingSize)) ||
      !(co_await selfConfig(guc::kKeyG2hCtbDescriptor, 2, base + kG2hDescriptor)) ||
      !(co_await selfConfig(guc::kKeyG2hCtbAddress, 2, base + kG2hRing)) ||
      !(co_await selfConfig(guc::kKeyG2hCtbSize, 1, kG2hRingSize))) {
    co_return false;
  }
  uint32_t enable[] = {guc::request(guc::kActionControlCtb), guc::kCtbEnable};
  if (!(co_await send(enable))) {
    co_return false;
  }
  base::logInfo("%s: the GuC's command transport buffers are enabled at GGTT %08x.", gt_.name(),
                base);
  co_return true;
}

} // namespace desktop::intel_gpu
