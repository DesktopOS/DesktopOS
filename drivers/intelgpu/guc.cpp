/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The GuC
 *   Desktop Drivers
 **********************************************************/
#include "guc.h"

#include "gt_setup.h"
#include "huc.h"
#include "ppgtt.h"

#include <algorithm>
#include <atomic>
#include <base/clock.h>
#include <base/commandline.h>
#include <base/log.h>
#include <base/timer.h>
#include <bit>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>

namespace desktop::intel_gpu {
namespace {
using namespace std::chrono_literals;

// Where the code goes in the WOPCM: below 8 KB is the GuC's stack.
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

// Translations invalidated through the GuC, and its answer: the type (all, a range of a VM's by
// ASID, or the GGTT's) in the low byte, heavy mode (0) in the next, and whether caches are
// flushed with them.
constexpr uint32_t kActionTlbInvalidation = 0x7000;
constexpr uint32_t kNoticeTlbInvalidationDone = 0x7001;
constexpr uint32_t kInvalidateTypePageSelective = 0x1;
constexpr uint32_t kInvalidateTypeGuc = 0x3;
constexpr uint32_t kInvalidateFlushCaches = 1u << 31;

// How long an invalidation waits for its answer before it is sent again, and when the GuC is taken
// not to answer it at all.
constexpr auto kInvalidationOverdue = 100ms;
constexpr auto kInvalidationLimit = 1000ms;

// GUC_CAPTURE_LIST_INDEX_PF: the lists for the driver's own contexts, rather than a VF's.
constexpr unsigned kCaptureListsPf = 0;
// What STATE_CAPTURE_NOTIFICATION says when the GuC ran out of room.
constexpr uint32_t kCaptureNoSpace = 1;
// How many captured groups are kept for resets to take; older ones are dropped.
constexpr size_t kKeptCaptures = 8;

// The option that turns the GuC's verbose log on, at a level from 0 to 3.
constexpr const char *kLogOption = "intelgpu.guclog";
// How many bytes of the log each line of a dump carries: 960 characters of base64.
constexpr size_t kDumpLine = 720;

std::string base64(const uint8_t *bytes, size_t size) {
  static constexpr char kDigits[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string text;
  text.reserve((size + 2) / 3 * 4);
  for (size_t at = 0; at < size; at += 3) {
    uint32_t group = uint32_t{bytes[at]} << 16;
    if (at + 1 < size) {
      group |= uint32_t{bytes[at + 1]} << 8;
    }
    if (at + 2 < size) {
      group |= bytes[at + 2];
    }
    text += kDigits[(group >> 18) & 0x3f];
    text += kDigits[(group >> 12) & 0x3f];
    text += (at + 1 < size) ? kDigits[(group >> 6) & 0x3f] : '=';
    text += (at + 2 < size) ? kDigits[group & 0x3f] : '=';
  }
  return text;
}

// The engine class of each GuC class, in the GuC's order.
constexpr unsigned kEngineClassOf[] = {gt::kClassRender,       gt::kClassVideoDecode,
                                       gt::kClassVideoEnhance, gt::kClassCopy,
                                       gt::kClassCompute,      gt::kClassOther};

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
  ctb_ = memory_.allocate(CommandTransport::kSize, "GuC command transport buffers");
  slpc_ = memory_.allocate(guc::kSlpcSharedDataSize, "SLPC shared data");
  scratch_ = memory_.allocate(4096, "GuC request data");
  // xe rounds the three queues up to a power of two, contiguous, uncached for the GPU.
  faultQueues_ = memory_.allocateContiguous(std::bit_ceil(guc::kUmQueues * guc::kUmQueueSize),
                                            "GuC page fault queues", true);
  if (!log_ || !ads_ || !ctb_ || !slpc_ || !scratch_ || !faultQueues_) {
    return false;
  }
  transport_ = std::make_unique<CommandTransport>(executor_, gt_, *ctb_);
  transport_->onMessage = [this](std::span<const uint32_t> message) { handleMessage(message); };
  return true;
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

// xe_guc_ads_populate for this GT's engines: the policies, which engines there are and their GuC
// numbering, each engine's register list for the GuC to restore after resetting it, the places of
// the golden contexts (filled once Submission records them), the registers the GuC captures at a
// hang, the page fault queues, the doorbells, the workaround KLVs and the private data.
void Guc::populateAds() {
  AdsLayout layout(firmware_.privateDataSize);
  std::memset(ads_->bytes(), 0, ads_->size());
  auto *blob = ads_->at<guc::AdsBlob>(0);
  auto base = ads_->ggtt();
  blob->policies.dpcPromoteTime = guc::kPolicyDpcPromoteMicroseconds;
  blob->policies.maxWorkItems = guc::kPolicyMaxWorkItems;
  blob->policies.globalFlags = 0;
  blob->policies.isValid = 1;
  std::memset(blob->systemInfo.mappingTable, guc::kInstancesPerClass,
              sizeof(blob->systemInfo.mappingTable));
  for (const auto &engine : setup_->engines) {
    blob->systemInfo.engineEnabledMasks[engine.gucClass] |= 1u << engine.instance;
    blob->systemInfo.mappingTable[engine.gucClass][engine.logicalInstance] =
        static_cast<uint8_t>(engine.instance);
  }

  // guc_mmio_reg_state_init: each engine's save-restore list, then RING_HWS_PGA, RING_IMR,
  // CCS_MODE where several compute engines share the render reset domain, and, for
  // Wa_16023105232 and Wa_14025941587, RING_IDLEDLY. Multicast registers name their steering.
  bool idleDelay = gt::workaround(*facts_, 16023105232) || gt::workaround(*facts_, 14025941587);
  bool ccsMode = std::popcount(setup_->mask(gt::kClassCompute)) > 1;
  const gt::Engine *renderDomain = nullptr;
  for (const auto &engine : setup_->engines) {
    if ((engine.engineClass == gt::kClassRender) || (engine.engineClass == gt::kClassCompute)) {
      renderDomain = &engine;
      break;
    }
  }
  auto *registers = ads_->at<guc::MmioRegister>(layout.registerLists);
  size_t used = 0;
  for (const auto &engine : setup_->engines) {
    size_t first = used;
    auto add = [&](uint32_t reg, uint32_t flags) {
      registers[used++] = {.offset = reg, .value = 0, .flags = flags, .mask = 0};
    };
    for (const auto &setting : engine.settings) {
      uint32_t flags = setting.masked ? guc::kRegisterMasked : 0;
      if (setting.mcr) {
        flags |= guc::kRegisterSteeringNeeded | guc::registerSteeringGroup(setting.group) |
                 guc::registerSteeringInstance(setting.instance);
      }
      add(setting.reg, flags);
    }
    add(gt::ringHwsPga(engine.base), 0);
    add(gt::ringImr(engine.base), 0);
    if (ccsMode && (&engine == renderDomain)) {
      add(gt::kCcsMode, 0);
    }
    if (idleDelay) {
      add(gt::ringIdleDelay(engine.base), 0);
    }
    blob->ads.registerStateList[engine.gucClass][engine.instance] = {
        .address =
            base + static_cast<uint32_t>(layout.registerLists + first * sizeof(guc::MmioRegister)),
        .count = static_cast<uint16_t>(used - first),
        .reserved = 0};
  }

  // guc_golden_lrc_init: a page-aligned context per engine class, in the GuC's class order,
  // filled once the default contexts are recorded (writeGoldenContext).
  auto golden = base + static_cast<uint32_t>(layout.goldenContexts);
  for (unsigned gucClass = 0; gucClass < std::size(kEngineClassOf); ++gucClass) {
    if (!blob->systemInfo.engineEnabledMasks[gucClass]) {
      continue;
    }
    auto engineClass = kEngineClassOf[gucClass];
    blob->ads.engineStateSize[gucClass] = static_cast<uint32_t>(gt::engineStateSize(engineClass));
    blob->ads.goldenContextLrca[gucClass] = golden;
    golden += static_cast<uint32_t>(gt::contextSize(engineClass));
  }

  writeCaptureLists(layout);

  // guc_um_init_params: Xe2's graphics IP can take page faults, so xe gives each GuC its page
  // fault, fault response and access counter queues, by physical and GGTT address.
  for (unsigned queue = 0; queue < guc::kUmQueues; ++queue) {
    auto offset = queue * guc::kUmQueueSize;
    blob->umInitParams.queues[queue].baseDpa = faultQueues_->deviceAddress(offset);
    blob->umInitParams.queues[queue].baseGgtt =
        faultQueues_->ggtt() + static_cast<uint32_t>(offset);
    blob->umInitParams.queues[queue].size = guc::kUmQueueSize;
  }
  blob->umInitParams.pageResponseTimeout = ~uint64_t{0};
  blob->ads.umInitData = base + static_cast<uint32_t>(offsetof(guc::AdsBlob, umInitParams));

  blob->systemInfo.genericGtSysinfo[guc::kSysinfoDoorbellsPerSqidi] =
      gt::doorbellsPerSqidi(gt_.read(gt::kDistDoorbellsPopulated)) + 1;

  // guc_waklv_init's KLVs, as xe's rules choose them for this GT and firmware.
  auto klvs = gt::workaroundKlvs(*facts_, firmware_.version);
  if (!klvs.empty()) {
    std::memcpy(ads_->bytes() + layout.workaroundKlvs, klvs.data(), klvs.size() * 4);
    blob->ads.workaroundKlvLow = base + static_cast<uint32_t>(layout.workaroundKlvs);
    blob->ads.workaroundKlvHigh = 0;
    blob->ads.workaroundKlvSize = static_cast<uint32_t>(klvs.size() * 4);
  }

  blob->ads.schedulerPolicies = base + static_cast<uint32_t>(offsetof(guc::AdsBlob, policies));
  blob->ads.gtSystemInfo = base + static_cast<uint32_t>(offsetof(guc::AdsBlob, systemInfo));
  blob->ads.privateData = base + static_cast<uint32_t>(layout.privateData);
}

// The empty list, its header's count zero, takes the capture area's first page; then, for each
// capture class with an engine, its class list and its instance list, and last the global list,
// each padded to a page as xe pads them. A list xe leaves empty, every VF's, and any for a class
// without engines is the empty one.
void Guc::writeCaptureLists(const AdsLayout &layout) {
  constexpr size_t kPage = 4096;
  auto *blob = ads_->at<guc::AdsBlob>(0);
  auto base = ads_->ggtt();
  auto none = base + static_cast<uint32_t>(layout.captureLists);
  for (unsigned index = 0; index < guc::kCaptureListIndexes; ++index) {
    for (unsigned klass = 0; klass < guc::kEngineClasses; ++klass) {
      blob->ads.captureClass[index][klass] = none;
      blob->ads.captureInstance[index][klass] = none;
    }
    blob->ads.captureGlobal[index] = none;
  }
  auto at = layout.captureLists + kPage;
  auto end = layout.captureLists + AdsLayout::kCaptureLists;
  auto place = [&](std::span<const capture::Register> registers) -> uint32_t {
    if (registers.empty()) {
      return none;
    }
    auto list = capture::encode(registers);
    auto size = (list.size() * 4 + kPage - 1) & ~(kPage - 1);
    if (at + size > end) {
      base::logError("%s: the ADS has no room for another capture list.", gt_.name());
      return none;
    }
    std::memcpy(ads_->bytes() + at, list.data(), list.size() * 4);
    auto address = base + static_cast<uint32_t>(at);
    at += size;
    return address;
  };
  unsigned classes = 0;
  for (const auto &engine : setup_->engines) {
    classes |= 1u << capture::captureClass(engine.engineClass);
  }
  for (unsigned klass = 0; klass < capture::kClasses; ++klass) {
    if (classes & (1u << klass)) {
      blob->ads.captureClass[kCaptureListsPf][klass] =
          place(capture::list(capture::kTypeClass, klass));
      blob->ads.captureInstance[kCaptureListsPf][klass] =
          place(capture::list(capture::kTypeInstance, klass));
    }
  }
  blob->ads.captureGlobal[kCaptureListsPf] = place(capture::list(capture::kTypeGlobal, 0));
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
// signature is, and the DMA of the header and code into the WOPCM at 8 KB.
base::Async<bool> Guc::transfer() {
  gt_.write(gt::kGucShimControl, gt::kGucEnableReadCacheLogic | gt::kGucEnableReadCacheForSram |
                                     gt::kGucEnableReadCacheForWopcm |
                                     gt::kGucEnableMiaClockGating |
                                     gt::gucMocsIndex(gt::kMocsUncached));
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

// xe_guc_reset, with Wa_14025883347's wait for a running GuC's SRAM handling first where xe's rules
// ask for it, so the reset does not cut a DMA short.
base::Async<bool> Guc::reset() {
  auto status = gt_.read(gt::kGucStatus);
  if (facts_ && gt::workaround(*facts_, 14025883347) && !(status & gt::kGucMiaInReset) &&
      (gt_.read(gt::kBootHashCheck) & gt::kGucBootUkernelValid)) {
    gt_.modify(gt::kGucMaxIdleCount, 0, gt::kGucIdleFlowDisable);
    uint32_t last = 0;
    if (!(co_await gt_.poll(gt::kGucStatus, 0xff00, guc::kLoadReady << 8, 100ms, 1ms, &last))) {
      base::logWarning("%s: the GuC was not ready with its idle flow off (status %08x).",
                       gt_.name(), last);
    }
    if (!(co_await gt_.poll(gt::kGucSramStatus, gt::kGucSramHandling, 0, 5ms, 1ms, &last))) {
      base::logWarning("%s: the GuC's SRAM handling did not finish (status %08x).", gt_.name(),
                       last);
    }
  }
  gt_.write(gt::kGdrst, gt::kGdrstGuc);
  uint32_t gdrst = 0;
  if (!(co_await gt_.poll(gt::kGdrst, gt::kGdrstGuc, 0, 5ms, 1ms, &gdrst)) ||
      !(gt_.read(gt::kGucStatus) & gt::kGucMiaInReset)) {
    base::logError("%s: the GuC did not reset (GDRST %08x, status %08x).", gt_.name(), gdrst,
                   gt_.read(gt::kGucStatus));
    co_return false;
  }
  if (transport_) {
    transport_->reset();
  }
  co_return true;
}

base::Async<bool> Guc::upload(bool full) {
  co_await raiseFrequency();
  GucParameters parameters{.logAddress = log_->ggtt(),
                           .adsAddress = ads_->ggtt(),
                           .deviceId = deviceId_,
                           .revision = revision_,
                           .full = full,
                           .workarounds = full ? gt::gucWorkarounds(*facts_, *setup_) : 0};
  auto verbosity = base::commandLineOption(kLogOption);
  if (verbosity && (verbosity->size() == 1) && ((*verbosity)[0] >= '0') &&
      ((*verbosity)[0] <= '3')) {
    parameters.logVerbosity = static_cast<uint32_t>((*verbosity)[0] - '0');
  }
  writeParameters(parameters);
  std::atomic_thread_fence(std::memory_order_seq_cst);
  if (!(co_await transfer())) {
    co_return false;
  }
  co_return co_await waitForReady();
}

base::Async<bool> Guc::loadMinimal() {
  if (!checkWopcm()) {
    co_return false;
  }
  auto status = gt_.read(gt::kGucStatus);
  if (!(status & gt::kGucMiaInReset)) {
    // Something started the GuC already: this driver before it restarted.
    base::logInfo("%s: the GuC is running (status %08x); resetting it.", gt_.name(), status);
    if (!(co_await reset())) {
      co_return false;
    }
  }
  populateMinimalAds();
  co_return co_await upload(false);
}

base::Async<bool> Guc::loadFull(const gt::Facts &facts, const gt::Setup &setup, Huc *huc,
                                bool &hucUploaded) {
  facts_ = &facts;
  setup_ = &setup;
  if (!(co_await reset())) {
    co_return false;
  }
  hucUploaded = huc && (co_await huc->transfer());
  populateAds();
  if (!(co_await upload(true))) {
    co_return false;
  }
  base::logInfo("%s: the GuC's full load runs, with %zu engines.", gt_.name(),
                setup.engines.size());
  co_return true;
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
  // guc_enable_irq: both GuCs share the enable, each has its own mask bit.
  gt_.write(gt::kGucInterruptEnable, gt::engine1(gt::kGucToHost));
  gt_.modify(gt::kGucInterruptMask,
             gt_.media() ? gt::engine0(gt::kGucToHost) : gt::engine1(gt::kGucToHost), 0);

  transport_->reset();
  using CT = CommandTransport;
  auto base = ctb_->ggtt();
  if (!(co_await selfConfig(guc::kKeyH2gCtbDescriptor, 2, base + CT::kH2gDescriptor)) ||
      !(co_await selfConfig(guc::kKeyH2gCtbAddress, 2, base + CT::kH2gRing)) ||
      !(co_await selfConfig(guc::kKeyH2gCtbSize, 1, CT::kH2gRingSize)) ||
      !(co_await selfConfig(guc::kKeyG2hCtbDescriptor, 2, base + CT::kG2hDescriptor)) ||
      !(co_await selfConfig(guc::kKeyG2hCtbAddress, 2, base + CT::kG2hRing)) ||
      !(co_await selfConfig(guc::kKeyG2hCtbSize, 1, CT::kG2hRingSize))) {
    co_return false;
  }
  uint32_t enable[] = {guc::request(guc::kActionControlCtb), guc::kCtbEnable};
  if (!(co_await send(enable))) {
    co_return false;
  }
  transport_->setEnabled(true);
  handleScratchMessage();
  base::logInfo("%s: the GuC's command transport buffers are enabled at GGTT %08x.", gt_.name(),
                base);
  co_return true;
}

// guc_handle_mmio_msg: what the GuC left in SOFT_SCRATCH(15) before messages could flow.
void Guc::handleScratchMessage() {
  constexpr uint32_t kCrashDumpPosted = 1u << 1;
  constexpr uint32_t kException = 1u << 30;
  auto message = gt_.read(gt::softScratch(15)) & (kCrashDumpPosted | kException);
  gt_.write(gt::softScratch(15), 0);
  if (message & kCrashDumpPosted) {
    fail("the GuC posted a crash dump");
  }
  if (message & kException) {
    fail("the GuC took an exception");
  }
}

void Guc::fail(const char *what) {
  base::logError("%s: %s.", gt_.name(), what);
  dumpLog(what);
  if (onFailure) {
    onFailure(what);
  }
}

void Guc::stop() {
  submissionEnabled_ = false;
  invalidating_.clear();
  invalidated_.notify();
  if (transport_) {
    transport_->setEnabled(false);
  }
  captures_.clear();
}

void Guc::interrupt(uint16_t bits) {
  if (bits & gt::kGucToHost) {
    transport_->countInterrupt();
    transport_->receive();
  }
  if ((bits & gt::kGucSoftware0) && gt_.wake(Gt::kDomainGt)) {
    handleScratchMessage();
    gt_.release(Gt::kDomainGt);
  }
}

base::Task Guc::wakeAt(base::MonotonicClock::time_point when) {
  auto timer = base::Timer::create();
  timer.set(when);
  (void)co_await base::Awaitable(executor_, timer.handle());
  invalidated_.notify();
}

// Its sequence number, which its answer repeats, is never 0.
std::optional<uint32_t> Guc::sendInvalidation(std::vector<uint32_t> &action) {
  if (!++invalidationsSent_) {
    ++invalidationsSent_;
  }
  auto seqno = action[1] = invalidationsSent_;
  if (!transport_->post(action)) {
    return std::nullopt;
  }
  invalidating_.insert(seqno);
  return seqno;
}

// The GuC gives the hardware about a millisecond for an invalidation, and drops one that takes
// longer without a word (i915's guc_send_invalidate_tlb), though the hardware may do the next one
// at once. So one without its own answer is sent again. A later one's answer says nothing of it.
base::Async<bool> Guc::finishInvalidation(std::vector<uint32_t> action, uint32_t seqno) {
  auto started = base::MonotonicClock::now();
  auto deadline = started + kInvalidationLimit;
  auto first = seqno;
  std::vector<uint32_t> sent{seqno};
  // Any of them answered will do, or none awaited any more, after a reset.
  auto done = [&] {
    return std::ranges::any_of(sent, [this](auto each) { return !invalidating_.contains(each); });
  };
  while (true) {
    auto overdue = std::min(base::MonotonicClock::now() + kInvalidationOverdue, deadline);
    executor_.spawn(wakeAt(overdue));
    while (!done() && (base::MonotonicClock::now() < overdue)) {
      co_await invalidated_;
    }
    if (done()) {
      break;
    }
    // The answer may be in the ring with no interrupt having said so.
    transport_->receive();
    if (done()) {
      base::logWarning("%s: the GuC finished invalidation %u, but no interrupt said so (%llu "
                       "interrupts so far).",
                       gt_.name(), first,
                       static_cast<unsigned long long>(transport_->interruptsSeen()));
      break;
    }
    if (base::MonotonicClock::now() >= deadline) {
      break;
    }
    if (auto again = sendInvalidation(action)) {
      sent.push_back(*again);
    }
  }

  auto finished = done();
  for (auto each : sent) {
    invalidating_.erase(each);
  }
  auto took = static_cast<long long>(
      std::chrono::duration_cast<std::chrono::milliseconds>(base::MonotonicClock::now() - started)
          .count());
  if (!finished) {
    auto [head, tail] = transport_->requestsRead();
    base::logError(
        "%s: the GuC did not finish invalidation %u (type %x, VM %u) in %lld ms, sent %zu "
        "times (its request ring is read to %u of %u).",
        gt_.name(), first, action[2] & 0xff, action.size() > 3 ? action[3] : 0, took, sent.size(),
        head, tail);
  } else if (sent.size() > 1) {
    base::logWarning("%s: the GuC dropped invalidation %u (type %x, VM %u) and finished it after "
                     "%lld ms, sent %zu times.",
                     gt_.name(), first, action[2] & 0xff, action.size() > 3 ? action[3] : 0, took,
                     sent.size());
  }
  co_return finished;
}

base::Task Guc::followInvalidation(std::vector<uint32_t> action, uint32_t seqno) {
  (void)co_await finishInvalidation(std::move(action), seqno);
}

bool Guc::invalidateGgtt() {
  if (!submissionEnabled_) {
    return false;
  }
  // Type GuC (the GGTT), heavy mode, flushing the caches with the translations.
  std::vector<uint32_t> action{kActionTlbInvalidation, 0,
                               kInvalidateTypeGuc | kInvalidateFlushCaches};
  auto seqno = sendInvalidation(action);
  if (seqno) {
    executor_.spawn(followInvalidation(std::move(action), *seqno));
  }
  return seqno.has_value();
}

base::Async<bool> Guc::invalidateVm(uint32_t asid, uint64_t start, uint64_t end) {
  if (!submissionEnabled_) {
    base::logError("%s: no VM's translations can be invalidated before the GuC schedules.",
                   gt_.name());
    co_return false;
  }
  auto range = ppgtt::invalidationRange(start, end);
  std::vector<uint32_t> action{kActionTlbInvalidation,
                               0,
                               kInvalidateTypePageSelective | kInvalidateFlushCaches,
                               asid,
                               static_cast<uint32_t>(range.start),
                               static_cast<uint32_t>(range.start >> 32),
                               static_cast<uint32_t>(std::countr_zero(range.length) - 12)};
  auto seqno = sendInvalidation(action);
  if (!seqno) {
    base::logError("%s: could not ask the GuC to invalidate VM %u's translations.", gt_.name(),
                   asid);
    co_return false;
  }
  co_return co_await finishInvalidation(std::move(action), *seqno);
}

bool Guc::writeGoldenContext(unsigned engineClass, std::span<const uint8_t> image) {
  auto *blob = ads_->at<guc::AdsBlob>(0);
  for (unsigned gucClass = 0; gucClass < std::size(kEngineClassOf); ++gucClass) {
    if ((kEngineClassOf[gucClass] != engineClass) || !blob->ads.goldenContextLrca[gucClass]) {
      continue;
    }
    auto offset = blob->ads.goldenContextLrca[gucClass] - ads_->ggtt();
    if ((image.size() != gt::contextSize(engineClass)) || (offset + image.size() > ads_->size())) {
      break;
    }
    std::memcpy(ads_->bytes() + offset, image.data(), image.size());
    std::atomic_thread_fence(std::memory_order_seq_cst);
    return true;
  }
  base::logError("%s: the ADS has no place for the default context of engine class %u.", gt_.name(),
                 engineClass);
  return false;
}

// The GuC's own requests and events: the submission's notices, and otherwise logged, the first
// few at least, and the ones that report a fault as errors.
void Guc::handleMessage(std::span<const uint32_t> message) {
  constexpr unsigned kLogged = 32;
  if (onSubmissionMessage && onSubmissionMessage(message)) {
    return;
  }
  auto action = guc::hxgAction(message[0]);
  if (action == kNoticeTlbInvalidationDone) {
    if ((message.size() >= 2) && invalidating_.erase(message[1])) {
      invalidated_.notify();
    }
    return;
  }
  switch (action) {
  case guc::kNoticeStateCapture:
    readCaptures(message.size() > 1 ? message[1] : 0);
    return;
  case guc::kNoticeFlushLogToFile:
    // The event buffer is half full; it is read only when dumped, so the GuC goes on overwriting
    // it, as it does under xe.
    return;
  case guc::kNoticeCrashDumpPosted:
    fail("the GuC posted a crash dump");
    return;
  case guc::kNoticeException:
    fail("the GuC took an exception");
    return;
  default:
    break;
  }
  if (loggedMessages_++ < kLogged) {
    std::string data;
    for (size_t index = 1; index < message.size() && index < 8; ++index) {
      data += " " + std::to_string(message[index]);
    }
    base::logInfo("%s: the GuC sent action %04x (%zu dwords)%s.", gt_.name(), action,
                  message.size(), data.c_str());
  }
}

void Guc::readCaptures(uint32_t status) {
  constexpr size_t kStateOffset = sizeof(guc::LogBufferState) * guc::kLogTypeStateCapture;
  if ((status & 0xff) == kCaptureNoSpace) {
    base::logWarning("%s: the GuC ran out of room to capture the engines' state.", gt_.name());
  }
  std::atomic_thread_fence(std::memory_order_seq_cst);
  guc::LogBufferState state;
  std::memcpy(&state, log_->bytes() + kStateOffset, sizeof(state));
  auto read = state.readPointer;
  auto write = state.sampledWritePointer;
  auto full = guc::logFullCount(state.flags);
  // An overflow, or pointers past the buffer, leave only the whole buffer to read.
  if (full != captureFullCount_) {
    base::logWarning("%s: the GuC's capture buffer overflowed.", gt_.name());
    captureFullCount_ = full;
    read = 0;
    write = guc::kLogStateCapture;
  } else if ((read > guc::kLogStateCapture) || (write > guc::kLogStateCapture)) {
    base::logError("%s: the GuC's capture buffer is in an invalid state (read %x, write %x).",
                   gt_.name(), read, write);
    read = 0;
    write = guc::kLogStateCapture;
  }
  auto groups = capture::parse({log_->bytes() + guc::kLogStateCaptureOffset, guc::kLogStateCapture},
                               read, write);
  for (auto &group : groups) {
    size_t engines = 0;
    for (const auto &captured : group.captures) {
      engines += captured.type == capture::kTypeInstance;
    }
    base::logInfo("%s: the GuC captured %zu engine%s state%s.", gt_.name(), engines,
                  engines == 1 ? "'s" : "s'", group.partial ? ", partly" : "");
    captures_.push_back(std::move(group));
    if (captures_.size() > kKeptCaptures) {
      captures_.pop_front();
    }
  }
  log_->write32(kStateOffset + offsetof(guc::LogBufferState, readPointer), write);
  log_->write32(kStateOffset + offsetof(guc::LogBufferState, flags),
                state.flags & ~guc::kLogFlushToFile);
  std::atomic_thread_fence(std::memory_order_seq_cst);
  uint32_t done[] = {guc::kActionLogBufferFlushComplete, guc::kLogTypeStateCapture};
  if (!transport_->post(done)) {
    base::logError("%s: could not give the GuC its capture buffer back.", gt_.name());
  }
}

const char *Guc::engineName(unsigned captureClass, unsigned instance) const {
  if (setup_) {
    for (const auto &engine : setup_->engines) {
      if ((capture::captureClass(engine.engineClass) == captureClass) &&
          (engine.instance == instance)) {
        return engine.name;
      }
    }
  }
  return "an unknown engine";
}

std::vector<std::string> Guc::takeCapture(uint16_t gucId) {
  static constexpr const char *kClassNames[] = {
      "render and compute", "video decode", "video enhancement", "copy", "GSC", "paging"};
  std::vector<std::string> lines;
  for (auto group = captures_.begin(); group != captures_.end(); ++group) {
    auto matches = std::any_of(group->captures.begin(), group->captures.end(),
                               [gucId](const capture::Captured &c) {
                                 return (c.type == capture::kTypeInstance) && (c.gucId == gucId);
                               });
    if (!matches) {
      continue;
    }
    for (const auto &captured : group->captures) {
      std::string what;
      if (captured.type == capture::kTypeGlobal) {
        what = "the GT";
      } else if (captured.type == capture::kTypeClass) {
        what = std::string("the ") +
               (captured.captureClass < std::size(kClassNames) ? kClassNames[captured.captureClass]
                                                               : "unknown") +
               " engines";
      } else {
        what = std::string(engineName(captured.captureClass, captured.instance)) + ", context " +
               std::to_string(captured.gucId);
      }
      lines.push_back(what + (group->partial ? " (partly)" : "") + ": " +
                      capture::describe(captured));
    }
    captures_.erase(group);
    break;
  }
  return lines;
}

void Guc::dumpLog(const char *why) {
  if (logDumped_ || !log_) {
    return;
  }
  logDumped_ = true;
  std::atomic_thread_fence(std::memory_order_seq_cst);
  std::string states;
  for (unsigned type = 0; type < 3; ++type) {
    guc::LogBufferState state;
    std::memcpy(&state, log_->bytes() + type * sizeof(state), sizeof(state));
    char text[160];
    snprintf(text, sizeof(text),
             "%s%s read %x, write %x, sampled %x, wrap %x, flags %x, version %x", type ? "; " : "",
             type == 0 ? "event" : (type == 1 ? "crash dump" : "capture"), state.readPointer,
             state.writePointer, state.sampledWritePointer, state.wrapOffset, state.flags,
             state.version);
    states += text;
  }
  base::logError("%s: the GuC's log, since %s (%s); its event and crash dump buffers follow in "
                 "base64, %zu bytes to a line:",
                 gt_.name(), why, states.c_str(), kDumpLine);
  struct Part {
    const char *name;
    size_t offset;
    size_t size;
  };
  for (const auto &part : {Part{"event", guc::kLogEventDataOffset, guc::kLogEventData},
                           Part{"crash", guc::kLogCrashDumpOffset, guc::kLogCrashDump}}) {
    for (size_t at = 0; at < part.size; at += kDumpLine) {
      auto size = std::min(kDumpLine, part.size - at);
      base::logError("%s: GuC log %s %05zx %s", gt_.name(), part.name, at,
                     base64(log_->bytes() + part.offset + at, size).c_str());
    }
  }
  base::logError("%s: the GuC's log ends.", gt_.name());
}

// xe_guc_post_load_init's requests, after Submission has given the GuC the golden contexts: the
// opt-in features xe asks for on GuC 70.83 (extended CAT error types, and on the primary GT dynamic
// context switch inhibition), and the primary GT's render and compute yield.
base::Async<bool> Guc::configure() {
  std::vector<uint32_t> features = {guc::klv(guc::kKlvOptInExtendedCatErrors, 0)};
  if (!gt_.media()) {
    features.push_back(guc::klv(guc::kKlvOptInDynamicInhibitContextSwitch, 0));
  }
  std::memcpy(scratch_->bytes(), features.data(), features.size() * 4);
  std::atomic_thread_fence(std::memory_order_seq_cst);
  uint32_t optIn[] = {guc::kActionOptInFeatures, scratch_->ggtt(), 0,
                      static_cast<uint32_t>(features.size())};
  if (!(co_await transport_->request(optIn))) {
    co_return false;
  }
  if (!gt_.media()) {
    uint32_t policies[] = {guc::kActionUpdateSchedulingPolicies,
                           guc::klv(guc::kKlvRenderComputeYield, 2),
                           guc::kRenderComputeYieldMilliseconds, guc::kRenderComputeYieldPercent};
    if (!(co_await transport_->request(policies))) {
      co_return false;
    }
  }
  base::logInfo("%s: the GuC took its features and policies over the command transport (%llu "
                "messages, %llu interrupts).",
                gt_.name(), static_cast<unsigned long long>(transport_->received()),
                static_cast<unsigned long long>(transport_->interruptsSeen()));
  // xe_guc_submit_enable: from here GGTT invalidations go through the GuC.
  submissionEnabled_ = true;
  co_return true;
}

base::Async<bool> Guc::authenticateHuc(uint32_t signature) {
  uint32_t request[] = {guc::kActionAuthenticateHuc, signature};
  if (!(co_await transport_->request(request))) {
    base::logError("%s: the GuC refused to authenticate the HuC.", gt_.name());
    co_return false;
  }
  co_return true;
}

bool Guc::slpcParameter(uint32_t id, uint32_t value) {
  uint32_t action[] = {guc::kActionSlpcRequest, guc::slpcEvent(guc::kSlpcEventParameterSet, 2), id,
                       value};
  if (!transport_->post(action)) {
    base::logError("%s: SLPC parameter %u could not be sent.", gt_.name(), id);
    return false;
  }
  return true;
}

base::Async<bool> Guc::slpcState(uint32_t state, std::chrono::milliseconds limit) {
  auto deadline = base::MonotonicClock::now() + limit;
  while (slpc_->read32(guc::kSlpcGlobalState) != state) {
    if (base::MonotonicClock::now() >= deadline) {
      co_return false;
    }
    co_await gt_.sleep(100us);
  }
  co_return true;
}

base::Async<bool> Guc::startPowerManagement() {
  auto cap = gt_.read(gt_.media() ? gt::kMediaRpStateCap : gt::kRpStateCap);
  rp0_ = gt::rp0(cap);
  rpn_ = gt::rpn(cap);
  std::memset(slpc_->bytes(), 0, slpc_->size());
  slpc_->write32(guc::kSlpcHeaderSize, guc::kSlpcSharedDataSize);
  std::atomic_thread_fence(std::memory_order_seq_cst);

  uint32_t reset[] = {guc::kActionSlpcRequest, guc::slpcEvent(guc::kSlpcEventReset, 2),
                      slpc_->ggtt(), 0};
  auto start = base::MonotonicClock::now();
  if (!transport_->post(reset)) {
    base::logError("%s: SLPC's reset could not be sent.", gt_.name());
    co_return false;
  }
  if (!(co_await slpcState(guc::kSlpcStateRunning, 1000ms))) {
    base::logError("%s: SLPC did not start (global state %u).", gt_.name(),
                   slpc_->read32(guc::kSlpcGlobalState));
    co_return false;
  }
  auto took =
      std::chrono::duration_cast<std::chrono::microseconds>(base::MonotonicClock::now() - start);

  // pc_modify_defaults on Panther Lake's platforms, which include Wildcat Lake.
  if (!slpcParameter(guc::kSlpcParameterTaskEnableDcc, 0) ||
      !slpcParameter(guc::kSlpcParameterTaskDisableDcc, 1) ||
      (!gt_.media() && !slpcParameter(guc::kSlpcParameterIbcVersion, 3))) {
    co_return false;
  }

  // pc_adjust_freq_bounds: the GuC's own maximum can be past RP0, which needs overclocking.
  uint32_t query[] = {guc::kActionSlpcRequest, guc::slpcEvent(guc::kSlpcEventQueryTaskState, 2),
                      slpc_->ggtt(), 0};
  if (!(co_await transport_->request(query))) {
    co_return false;
  }
  std::atomic_thread_fence(std::memory_order_seq_cst);
  auto frequencies = slpc_->read32(guc::kSlpcTaskFrequencies);
  auto maximum = gt::ratioMhz(guc::slpcMaxUnslice(frequencies));
  auto minimum = gt::ratioMhz(guc::slpcMinUnslice(frequencies));
  if ((maximum > gt::ratioMhz(rp0_)) &&
      !slpcParameter(guc::kSlpcParameterMaxUnsliceMhz, gt::ratioMhz(rp0_))) {
    co_return false;
  }
  if ((minimum > gt::ratioMhz(rp0_)) &&
      !slpcParameter(guc::kSlpcParameterMinUnsliceMhz, gt::ratioMhz(rp0_))) {
    co_return false;
  }
  if (!slpcParameter(guc::kSlpcParameterStrategies, guc::kSlpcStrategyCompute) ||
      !slpcParameter(guc::kSlpcParameterPowerProfile, guc::kSlpcPowerProfileBase)) {
    co_return false;
  }

  // xe_guc_rc_enable: RC6 under the GuC's control.
  uint32_t rc[] = {guc::kActionSetupGucRc, guc::kGucRcFirmwareControl};
  if (!transport_->post(rc)) {
    base::logError("%s: GuC RC could not be set up.", gt_.name());
    co_return false;
  }
  base::logInfo("%s: SLPC runs (started in %lld us; task status %08x, its range %u to %u MHz, "
                "fused %u to %u MHz), and RC6 is the GuC's.",
                gt_.name(), static_cast<long long>(took.count()),
                slpc_->read32(guc::kSlpcTaskStatus), minimum, std::min(maximum, gt::ratioMhz(rp0_)),
                gt::ratioMhz(rpn_), gt::ratioMhz(rp0_));
  co_return true;
}

} // namespace desktop::intel_gpu
