/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The GPU's GTs
 *   Desktop Drivers
 **********************************************************/
#include "gpu.h"

#include "gt_setup.h"

#include <base/log.h>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

namespace desktop::intel_gpu {
namespace {
// The GuC firmware for Panther Lake, which Wildcat Lake's GTs run, under the name linux-firmware
// gives it. Both GTs load the one image.
constexpr const char *kGucPath = "/Desktop/Firmware/xe/ptl_guc_70.bin";

// The IP versions this driver knows, as GMD_ID gives them: Xe3 LPG 30.03 and Xe3 LPM 30.02.
constexpr unsigned kGraphicsVersion = 3003;
constexpr unsigned kMediaVersion = 3002;

// How many unexpected engine interrupts are logged.
constexpr unsigned kLoggedEngineInterrupts = 16;

unsigned version(uint32_t id) { return gt::gmdArch(id) * 100 + gt::gmdRelease(id); }

// Every domain a GT has: the GT's own and its engines'.
uint32_t allDomains(const Gt &gt) {
  uint32_t domains = gt::kDomainGt;
  for (const auto &engine : gt::engines(gt.media())) {
    domains |= engine.domain;
  }
  return domains;
}
} // namespace

Gpu::Gpu(base::Executor &executor, const Mmio &mmio, base::Device access, base::Pageset configPages,
         base::Vmar configMapping, volatile uint8_t *configuration, uint16_t deviceId,
         uint8_t revision)
    : executor_(executor), mmio_(mmio), access_(std::move(access)),
      configPages_(std::move(configPages)), configMapping_(std::move(configMapping)),
      configuration_(configuration), deviceId_(deviceId), revision_(revision), ggtt_(mmio),
      memory_(access_, ggtt_), interrupts_(executor, mmio),
      primary_(executor, mmio, Gt::Kind::kPrimary), media_(executor, mmio, Gt::Kind::kMedia) {
  // ggtt_invalidate_gt_tlb for each GT, with its GT domain awake, as xe invalidates before the
  // GuC communicates.
  for (auto *gt : {&primary_, &media_}) {
    ggtt_.addInvalidator([gt] {
      if (gt->wake(Gt::kDomainGt)) {
        gt->invalidateGgtt();
        gt->release(Gt::kDomainGt);
      }
    });
  }
  interrupts_.onSource = [this](const Interrupts::Source &source) { onInterrupt(source); };
}

base::Async<bool> Gpu::start() {
  auto graphics = primary_.gmdId();
  auto media = media_.gmdId();
  base::logInfo("GPU: graphics %u.%02u revision %u, media %u.%02u revision %u; device %04x "
                "revision %u.",
                gt::gmdArch(graphics), gt::gmdRelease(graphics), gt::gmdRevision(graphics),
                gt::gmdArch(media), gt::gmdRelease(media), gt::gmdRevision(media), deviceId_,
                revision_);
  if ((version(graphics) != kGraphicsVersion) || (version(media) != kMediaVersion)) {
    base::logError("GPU: not the Xe3 graphics and media this driver knows; leaving the GTs alone.");
    co_return false;
  }

  std::ifstream file(kGucPath, std::ios::binary);
  if (!file) {
    base::logError("GPU: no GuC firmware at %s; the GTs stay as they are.", kGucPath);
    co_return false;
  }
  std::string why;
  firmware_ = GucFirmware::parse({std::istreambuf_iterator<char>(file), {}}, why);
  if (!firmware_) {
    base::logError("GPU: %s is not GuC firmware this driver loads: %s.", kGucPath, why.c_str());
    co_return false;
  }
  base::logInfo("GPU: GuC firmware %u.%u.%u (submission interface %u.%u.%u), %u bytes of code, "
                "a %u-byte signature, %u KiB of private data.",
                guc::versionMajor(firmware_->version), guc::versionMinor(firmware_->version),
                guc::versionPatch(firmware_->version),
                guc::versionMajor(firmware_->submissionVersion),
                guc::versionMinor(firmware_->submissionVersion),
                guc::versionPatch(firmware_->submissionVersion), firmware_->codeSize,
                firmware_->signatureSize, firmware_->privateDataSize >> 10);

  // The PAT, which the GGTT's entries name, before anything is mapped (xe_gt_init_early).
  for (auto *gt : {&primary_, &media_}) {
    if (!gt->wake(Gt::kDomainGt)) {
      co_return false;
    }
    gt->programPat();
    gt->release(Gt::kDomainGt);
  }

  image_ = memory_.allocate(firmware_->bytes.size(), "GuC firmware");
  if (!image_) {
    co_return false;
  }
  std::memcpy(image_->bytes(), firmware_->bytes.data(), firmware_->bytes.size());

  // The interrupt, before the GuCs can raise one (xe_irq_install). Without it, the command
  // transport is read when a request's answer is overdue, which is slow but shows whether the
  // GuC answered.
  interruptsStarted_ = interrupts_.start(access_, configuration_);
  if (!interruptsStarted_) {
    base::logError("GPU: going on without interrupts; each request to a GuC will take a second.");
  }

  primaryGuc_ = std::make_unique<Guc>(executor_, primary_, memory_, *firmware_, *image_, deviceId_,
                                      revision_);
  mediaGuc_ =
      std::make_unique<Guc>(executor_, media_, memory_, *firmware_, *image_, deviceId_, revision_);
  if (!primaryGuc_->allocate() || !mediaGuc_->allocate()) {
    co_return false;
  }
  // xe brings up the primary GT completely, then the media GT.
  if (!(co_await loadMinimal(primary_, *primaryGuc_)) ||
      !(co_await loadFull(primary_, *primaryGuc_)) || !(co_await loadMinimal(media_, *mediaGuc_)) ||
      !(co_await loadFull(media_, *mediaGuc_))) {
    co_return false;
  }
  base::logInfo("GPU: both GTs are set up and their GuCs manage their power (%llu interrupts).",
                static_cast<unsigned long long>(interrupts_.interrupts()));
  co_return true;
}

// The GuC's first load, as xe_uc_init_hwconfig and xe_guc_min_load_for_hwconfig make it: with the
// GT domain awake, a minimal ADS, the hardware configuration read from the primary GT's, and the
// command transport enabled.
base::Async<bool> Gpu::loadMinimal(Gt &gt, Guc &guc) {
  if (!gt.wake(Gt::kDomainGt)) {
    co_return false;
  }
  bool started = co_await guc.loadMinimal();
  if (started && !gt.media()) {
    started = co_await guc.readHwconfig();
  }
  if (started) {
    started = co_await guc.enableCommunication();
  }
  gt.release(Gt::kDomainGt);
  co_return started;
}

// xe_gt_init's part with every domain awake, then xe_uc_load_hw less the golden contexts and the
// HuC: the GT set up, the GuC's full load, its communication, configuration, SLPC and RC6. The
// domains are let go afterwards, so the GT can sleep.
base::Async<bool> Gpu::loadFull(Gt &gt, Guc &guc) {
  if (!gt.wake(Gt::kDomainGt)) {
    co_return false;
  }
  bool done = setUp(gt);
  auto domains = allDomains(gt);
  if (done) {
    done = gt.wake(domains);
    if (done) {
      done = (co_await guc.loadFull()) && (co_await guc.enableCommunication()) &&
             (co_await guc.configure()) && (co_await guc.startPowerManagement());
      gt.release(domains);
    }
  }
  gt.release(Gt::kDomainGt);
  co_return done;
}

// What xe reads of a GT's fuses (xe_gt_topology_init, read_compute_fuses and read_media_fuses),
// logged, with its engines checked against the ones this driver sets up.
void Gpu::readTopology(Gt &gt) {
  if (!gt.media()) {
    auto geometry = gt.read(gt::kGeometryDssEnable);
    auto compute = gt.read(gt::kComputeDssEnable);
    auto eus = gt.read(gt::kEuEnable);
    auto l3 = gt.read(gt::kL3BankEnable);
    auto engines = gt::computeEngines(gt.read(gt::kFuse4));
    base::logInfo("%s: DSS %x geometry, %x compute; EUs %x per DSS; L3 banks %x; compute engines "
                  "%x (fuse3 %08x).",
                  gt.name(), geometry, compute, eus, l3, engines, gt.read(gt::kMirrorFuse3));
    if (engines != 1) {
      base::logWarning("%s: the fuses give compute engines %x where the driver sets up ccs0 only.",
                       gt.name(), engines);
    }
    return;
  }
  auto fuse = gt.read(gt::kMediaEngineFuses);
  base::logInfo("%s: video decode engines %x, enhancement engines %x.", gt.name(),
                gt::decodeEngines(fuse), gt::enhanceEngines(fuse));
  if ((gt::decodeEngines(fuse) != 1) || (gt::enhanceEngines(fuse) != 1)) {
    base::logWarning("%s: the fuses differ from the vcs0 and vecs0 the driver sets up.", gt.name());
  }
}

// xe_irq_enable_hwe for the engines the driver sets up: user and flush interrupts enabled and
// unmasked per engine. The GSC's and PXP's are left masked.
void Gpu::enableEngineInterrupts(Gt &gt) {
  constexpr uint32_t kCommon = gt::kUserInterrupt | gt::kFlushComplete;
  if (!gt.media()) {
    mmio_.write(gt::kRenderCopyInterruptEnable, gt::engine1(kCommon) | gt::engine0(kCommon));
    mmio_.write(gt::kCcsInterruptEnable, gt::engine1(kCommon));
    mmio_.write(gt::kRcs0InterruptMask, ~gt::engine1(kCommon));
    mmio_.write(gt::kBcsInterruptMask, ~gt::engine1(kCommon));
    mmio_.write(gt::kBcs78InterruptMask, ~(gt::engine1(kCommon) | gt::engine0(kCommon)));
    mmio_.write(gt::kCcs01InterruptMask, ~(gt::engine1(kCommon) | gt::engine0(kCommon)));
    return;
  }
  mmio_.write(gt::kVcsVecsInterruptEnable, gt::engine1(kCommon) | gt::engine0(kCommon));
  mmio_.write(gt::kVcs01InterruptMask, ~(gt::engine1(kCommon) | gt::engine0(kCommon)));
  mmio_.write(gt::kVecs01InterruptMask, ~(gt::engine1(kCommon) | gt::engine0(kCommon)));
}

// The part of xe_gt_init that programs the hardware before the GuC's full load, in the order of
// xe's probe trace: the fuses, compression's coherence, the engines' interrupts, power gating,
// then with every domain awake the GT's save-restore list, the MOCS, and each engine's list, status
// page and idle delay. The GT domain is awake.
bool Gpu::setUp(Gt &gt) {
  readTopology(gt);
  gt.multicastWrite(gt::kGamReqStreamControl,
                    gt.unicastReadAny(gt::kGamReqStreamControl) | gt::kCompressionOneWayCoherent);
  if (gt.media()) {
    gt.modify(gt::kGamWalkControl, 0, gt::kCompressionOneWayCoherentWalk);
  } else {
    gt.multicastWrite(gt::kGamWalkControl,
                      gt.unicastReadAny(gt::kGamWalkControl) | gt::kCompressionOneWayCoherentWalk);
  }
  enableEngineInterrupts(gt);
  gt.write(gt::kPowergateEnable, gt.media() ? gt::kMediaPowergates : gt::kPrimaryPowergates);

  auto domains = allDomains(gt);
  if (!gt.wake(domains)) {
    return false;
  }
  for (const auto &setting : gt::gtSettings(gt.media())) {
    gt.apply(setting);
  }
  auto timestamp = gt::timestampPicoseconds(gt.read(gt::kRpmConfig0));
  for (unsigned index = 0; index < gt::kMocs.size(); ++index) {
    gt.write(gt::kGlobalMocs + index * 4, gt::kMocs[index]);
  }
  bool done = true;
  for (const auto &engine : gt::engines(gt.media())) {
    for (const auto &setting : engine.settings) {
      gt.apply(setting);
    }
    auto page = memory_.allocate(4096, "engine status page");
    if (!page) {
      done = false;
      break;
    }
    gt.write(gt::ringHwsPga(engine.base), page->ggtt());
    statusPages_.push_back(std::move(page));
    gt::IdleDelay delay{};
    if (gt::idleDelay(gt.read(gt::ringIdleDelay(engine.base)),
                      gt.read(gt::ringPowerContextMaxCount(engine.base)), timestamp, delay)) {
      gt.write(gt::ringIdleDelay(engine.base), delay.value);
      base::logInfo("%s: %s's idle delay set to %u ns (below %u ns).", gt.name(), engine.name,
                    delay.nanoseconds, delay.maximum);
    }
  }
  gt.release(domains);
  if (done) {
    base::logInfo("%s: set up with %zu engines.", gt.name(), gt::engines(gt.media()).size());
  }
  return done;
}

void Gpu::onInterrupt(const Interrupts::Source &source) {
  if (source.engineClass == Interrupts::kClassOther) {
    if ((source.instance == Interrupts::kInstancePrimaryGuc) && primaryGuc_) {
      primaryGuc_->interrupt(source.bits);
      return;
    }
    if ((source.instance == Interrupts::kInstanceMediaGuc) && mediaGuc_) {
      mediaGuc_->interrupt(source.bits);
      return;
    }
  }
  if (loggedEngineInterrupts_++ < kLoggedEngineInterrupts) {
    base::logInfo("GPU: an interrupt from class %u instance %u, bits %04x.", source.engineClass,
                  source.instance, source.bits);
  }
}
} // namespace desktop::intel_gpu
