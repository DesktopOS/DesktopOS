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
uint32_t allDomains(const gt::Setup &setup) {
  uint32_t domains = gt::kDomainGt;
  for (const auto &engine : setup.engines) {
    domains |= engine.domain;
  }
  return domains;
}

// xe's stepping names, from GMD_ID's revision: A0 is 0, majors four apart.
std::string stepping(unsigned revision) {
  return std::string(1, static_cast<char>('A' + revision / 4)) + std::to_string(revision % 4);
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
  // ggtt_invalidate_gt_tlb for each GT: through its GuC once that schedules contexts, as xe's
  // send_tlb_inval_ggtt does, and before then through the GT's registers with its domain awake.
  for (auto *gt : {&primary_, &media_}) {
    ggtt_.addInvalidator([this, gt] {
      auto *guc = gt->media() ? mediaGuc_.get() : primaryGuc_.get();
      if (guc && guc->invalidateGgtt()) {
        return;
      }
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
  co_return co_await checkVm();
}

// One VM with scratch pages, as Mesa makes them, used by every engine of both GTs: each writes
// through its page tables to a buffer mapped high in the 48-bit space, to a range mapped to
// nothing and to an unmapped one (both of which drop the write rather than fault), and the buffer
// is read back. The buffer is then unmapped, which invalidates both GTs' translations, and mapped
// elsewhere, and a write to its old address must not reach it.
base::Async<bool> Gpu::checkVm() {
  constexpr uint64_t kTarget = 0x0000'0008'0000'0000;
  constexpr uint64_t kMoved = 0x0000'7fff'f000'0000;
  constexpr uint64_t kNothing = 0x0000'0010'0000'0000;
  constexpr uint64_t kUnmapped = 0x0000'4000'0000'0000;
  constexpr uint64_t kBatches = 0x0000'0001'0000'0000;
  constexpr size_t kTargetSize = 0x2000;
  constexpr unsigned kCachedCoherent = 1;
  auto vm = Vm::create(memory_, {primaryGuc_.get(), mediaGuc_.get()}, nextAsid_++, true);
  auto target = memory_.allocatePages(kTargetSize, "VM check");
  if (!vm || !target) {
    co_return false;
  }
  std::memset(target->bytes(), 0, kTargetSize);
  if (!vm->map(kTarget, *target, 0, kTargetSize, kCachedCoherent, false) ||
      !vm->mapNull(kNothing, ppgtt::kPage)) {
    co_return false;
  }
  std::string report;
  bool passed = true;
  unsigned index = 0;
  for (unsigned gt = 0; gt < 2; ++gt) {
    for (const auto &engine : setups_[gt].engines) {
      uint32_t value = 0x7e570000 | index;
      std::vector<uint32_t> batch;
      lrc::storeThroughVm(batch, kTarget + index * 8, value);
      lrc::storeThroughVm(batch, kNothing + index * 8, value);
      lrc::storeThroughVm(batch, kUnmapped + index * 8, value);
      batch.push_back(lrc::kBatchBufferEnd);
      bool ran = co_await submissions_[gt]->runInVm(*vm, engine, batch, kBatches + index * 0x10000);
      auto found = target->read32(index * 8);
      if (!ran || (found != value)) {
        base::logError("GPU: %s did not write through VM %u's page tables (found %08x, not %08x).",
                       engine.name, vm->asid(), found, value);
        passed = false;
      } else {
        report += std::string(report.empty() ? "" : ", ") + engine.name;
      }
      ++index;
    }
  }
  if (!passed) {
    co_return false;
  }
  // Moved: the old address now reads and writes nothing, the new one reaches the buffer.
  auto before = target->read32(0);
  if (!(co_await vm->unmap(kTarget, kTargetSize)) ||
      !vm->map(kMoved, *target, 0, kTargetSize, kCachedCoherent, false)) {
    co_return false;
  }
  std::vector<uint32_t> batch;
  lrc::storeThroughVm(batch, kTarget, 0xdead0000);
  lrc::storeThroughVm(batch, kMoved + 0x1000, 0x600d0000);
  batch.push_back(lrc::kBatchBufferEnd);
  const auto &rcs0 = setups_[0].engines.front();
  bool ran = co_await submissions_[0]->runInVm(*vm, rcs0, batch, kBatches + index * 0x10000);
  if (!ran || (target->read32(0) != before) || (target->read32(0x1000) != 0x600d0000)) {
    base::logError("GPU: after VM %u's buffer moved, its old address wrote %08x (was %08x) and "
                   "its new one %08x.",
                   vm->asid(), target->read32(0), before, target->read32(0x1000));
    co_return false;
  }
  if (!(co_await vm->unmap(kMoved, kTargetSize))) {
    co_return false;
  }
  base::logInfo("GPU: VM %u's page tables took writes from %s, dropped those to nothing, and "
                "followed its buffer's move.",
                vm->asid(), report.c_str());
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

// xe_gt_init's part with every domain awake, then xe_uc_load_hw less the HuC: the GT set up, the
// GuC's full load, its communication, the default contexts recorded, its configuration, SLPC and
// RC6. The domains are let go afterwards, so the GT can sleep, and a batch is run on each engine
// to check submission works without them.
base::Async<bool> Gpu::loadFull(Gt &gt, Guc &guc) {
  if (!gt.wake(Gt::kDomainGt)) {
    co_return false;
  }
  bool done = readFacts(gt) && setUp(gt);
  auto index = gt.media() ? 1 : 0;
  auto domains = allDomains(setups_[index]);
  if (done) {
    done = gt.wake(domains);
    if (done) {
      done = (co_await guc.loadFull(facts_[index], setups_[index])) &&
             (co_await guc.enableCommunication());
      if (done) {
        submissions_[index] =
            std::make_unique<Submission>(executor_, gt, guc, memory_, setups_[index]);
        done = (co_await submissions_[index]->recordDefaultContexts()) &&
               (co_await guc.configure()) && (co_await guc.startPowerManagement());
      }
      gt.release(domains);
    }
  }
  gt.release(Gt::kDomainGt);
  if (done) {
    done = co_await submissions_[index]->checkEngines();
  }
  co_return done;
}

// What xe reads of a GT to decide its engines and settings (xe_gt_topology_init, the hw engines'
// fuses, its IP version and stepping), and what xe's rules make of it, logged. False after
// logging where the rules have nothing for this GT.
bool Gpu::readFacts(Gt &gt) {
  auto index = gt.media() ? 1 : 0;
  auto &facts = facts_[index];
  auto id = gt.gmdId();
  facts.media = gt.media();
  facts.version = version(id);
  facts.revision = gt::gmdRevision(id);
  // The GSC's firmware is not loaded yet (G8 in drivers/xps13-proposal.md).
  facts.gscFirmware = false;
  if (!gt.media()) {
    for (unsigned n = 0; n < 3; ++n) {
      facts.geometryDss[n] = gt.read(gt::geometryDssEnable(n));
      facts.computeDss[n] = gt.read(gt::computeDssEnable(n));
    }
    facts.fuse3 = gt.read(gt::kMirrorFuse3);
    facts.fuse4 = gt.read(gt::kFuse4);
    facts.l3BankEnable = gt.read(gt::kL3BankEnable);
    // dss_per_group: the hardware configuration's maximum subslices over its maximum slices, or
    // xe's fallback where either is missing.
    uint32_t slices = 0;
    uint32_t subslices = 0;
    if (auto entries = parseHwconfig(primaryGuc_->hwconfig())) {
      for (const auto &entry : *entries) {
        if ((entry.key == 1) && !entry.values.empty()) {
          slices = entry.values[0];
        } else if ((entry.key == 70) && !entry.values.empty()) {
          subslices = entry.values[0];
        }
      }
    }
    facts.dssPerGroup = (slices && subslices) ? (subslices + slices - 1) / slices : 0;
    if (!facts.dssPerGroup) {
      base::logError("%s: the hardware configuration lacks its slice and subslice counts; steering "
                     "by xe's fallback.",
                     gt.name());
    }
  } else {
    facts.mediaFuse = gt.read(gt::kMediaEngineFuses);
  }

  auto &setup = setups_[index] = gt::setUp(facts);
  std::string engines;
  for (const auto &engine : setup.engines) {
    engines += std::string(engines.empty() ? "" : ", ") + engine.name;
  }
  if (!gt.media()) {
    base::logInfo("%s: graphics %u.%02u stepping %s; DSS %x geometry, %x compute, %u to a group; "
                  "L3 banks %x on nodes %x; fuse4 %08x; engines %s.",
                  gt.name(), facts.version / 100, facts.version % 100,
                  stepping(facts.revision).c_str(), facts.geometryDss[0], facts.computeDss[0],
                  facts.dssPerGroup, facts.l3BankEnable, facts.fuse3 >> 16, facts.fuse4,
                  engines.c_str());
  } else {
    base::logInfo("%s: media %u.%02u stepping %s; engine fuses %08x; engines %s.", gt.name(),
                  facts.version / 100, facts.version % 100, stepping(facts.revision).c_str(),
                  facts.mediaFuse, engines.c_str());
  }
  if (!setup.problem.empty()) {
    base::logError("%s: not set up: %s.", gt.name(), setup.problem.c_str());
    return false;
  }
  return true;
}

// xe_irq_enable_hwe for the engines present: user and flush interrupts enabled and unmasked per
// engine, a mask register serving a pair of instances. The GSC's and PXP's stay masked.
void Gpu::enableEngineInterrupts(Gt &gt) {
  constexpr uint32_t kCommon = gt::kUserInterrupt | gt::kFlushComplete;
  constexpr uint32_t kPair = ~(gt::engine1(kCommon) | gt::engine0(kCommon));
  const auto &setup = setups_[gt.media() ? 1 : 0];
  auto pairs = [this](uint32_t mask, std::initializer_list<uint32_t> registers, unsigned first) {
    unsigned pair = 0;
    for (auto reg : registers) {
      if (mask & (3u << (first + 2 * pair))) {
        mmio_.write(reg, kPair);
      }
      ++pair;
    }
  };
  if (!gt.media()) {
    mmio_.write(gt::kRenderCopyInterruptEnable, gt::engine1(kCommon) | gt::engine0(kCommon));
    auto compute = setup.mask(gt::kClassCompute);
    if (compute) {
      mmio_.write(gt::kCcsInterruptEnable, gt::engine1(kCommon));
    }
    mmio_.write(gt::kRcs0InterruptMask, ~gt::engine1(kCommon));
    mmio_.write(gt::kBcsInterruptMask, ~gt::engine1(kCommon));
    // BCS1 and up pair from 1 (BCS1_BCS2 ... BCS7_BCS8); the XPS 13 has BCS8.
    pairs(setup.mask(gt::kClassCopy),
          {gt::kBcs12InterruptMask, gt::kBcs34InterruptMask, gt::kBcs56InterruptMask,
           gt::kBcs78InterruptMask},
          1);
    pairs(compute, {gt::kCcs01InterruptMask, gt::kCcs23InterruptMask}, 0);
    return;
  }
  mmio_.write(gt::kVcsVecsInterruptEnable, gt::engine1(kCommon) | gt::engine0(kCommon));
  pairs(setup.mask(gt::kClassVideoDecode),
        {gt::kVcs01InterruptMask, gt::kVcs23InterruptMask, gt::kVcs45InterruptMask,
         gt::kVcs67InterruptMask},
        0);
  pairs(setup.mask(gt::kClassVideoEnhance), {gt::kVecs01InterruptMask, gt::kVecs23InterruptMask},
        0);
}

// The part of xe_gt_init that programs the hardware before the GuC's full load, in the order of
// xe's probe trace: compression's coherence, the engines' interrupts, power gating, then with every
// domain awake the GT's save-restore list, the MOCS, and each engine's list, status page and idle
// delay. The GT domain is awake.
bool Gpu::setUp(Gt &gt) {
  auto index = gt.media() ? 1 : 0;
  const auto &facts = facts_[index];
  const auto &setup = setups_[index];
  auto coherence = gt::steering(facts, gt::kGamReqStreamControl);
  gt.multicastWrite(gt::kGamReqStreamControl,
                    gt.unicastRead(gt::kGamReqStreamControl, coherence.group, coherence.instance) |
                        gt::kCompressionOneWayCoherent);
  if (gt.media()) {
    gt.modify(gt::kGamWalkControl, 0, gt::kCompressionOneWayCoherentWalk);
  } else {
    auto walk = gt::steering(facts, gt::kGamWalkControl);
    gt.multicastWrite(gt::kGamWalkControl,
                      gt.unicastRead(gt::kGamWalkControl, walk.group, walk.instance) |
                          gt::kCompressionOneWayCoherentWalk);
  }
  enableEngineInterrupts(gt);
  gt.write(gt::kPowergateEnable, setup.powergates);

  auto domains = allDomains(setup);
  if (!gt.wake(domains)) {
    return false;
  }
  for (const auto &setting : setup.settings) {
    gt.apply(setting);
  }
  auto timestamp = gt::timestampPicoseconds(gt.read(gt::kRpmConfig0));
  for (unsigned entry = 0; entry < gt::kMocs.size(); ++entry) {
    gt.write(gt::kGlobalMocs + entry * 4, gt::kMocs[entry]);
  }
  bool idleDelays = gt::workaround(facts, 16023105232) || gt::workaround(facts, 14025941587);
  bool done = true;
  for (const auto &engine : setup.engines) {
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
    if (idleDelays &&
        gt::idleDelay(gt.read(gt::ringIdleDelay(engine.base)),
                      gt.read(gt::ringPowerContextMaxCount(engine.base)), timestamp, delay)) {
      gt.write(gt::ringIdleDelay(engine.base), delay.value);
      base::logInfo("%s: %s's idle delay set to %u ns (below %u ns).", gt.name(), engine.name,
                    delay.nanoseconds, delay.maximum);
    }
  }
  gt.release(domains);
  if (done) {
    size_t settings = setup.settings.size();
    for (const auto &engine : setup.engines) {
      settings += engine.settings.size();
    }
    base::logInfo("%s: set up with %zu engines and %zu register settings.", gt.name(),
                  setup.engines.size(), settings);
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
  // The media GT's engines are the decode and enhancement ones.
  auto media = (source.engineClass == gt::kClassVideoDecode) ||
               (source.engineClass == gt::kClassVideoEnhance);
  if ((source.engineClass != Interrupts::kClassOther) && submissions_[media ? 1 : 0]) {
    submissions_[media ? 1 : 0]->engineInterrupt(source.engineClass, source.instance, source.bits);
    return;
  }
  if (loggedEngineInterrupts_++ < kLoggedEngineInterrupts) {
    base::logInfo("GPU: an interrupt from class %u instance %u, bits %04x.", source.engineClass,
                  source.instance, source.bits);
  }
}
} // namespace desktop::intel_gpu
