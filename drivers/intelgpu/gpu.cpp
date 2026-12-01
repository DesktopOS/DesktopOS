/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The GPU's GTs
 *   Desktop Drivers
 **********************************************************/
#include "gpu.h"

#include <base/log.h>
#include <cstring>
#include <fstream>
#include <iterator>

namespace desktop::intel_gpu {
namespace {
// The GuC firmware for Panther Lake, which Wildcat Lake's GTs run, under the name linux-firmware
// gives it. Both GTs load the one image.
constexpr const char *kGucPath = "/Desktop/Firmware/xe/ptl_guc_70.bin";

// The IP versions this driver knows, as GMD_ID gives them: Xe3 LPG 30.03 and Xe3 LPM 30.02.
constexpr unsigned kGraphicsVersion = 3003;
constexpr unsigned kMediaVersion = 3002;

unsigned version(uint32_t id) { return gt::gmdArch(id) * 100 + gt::gmdRelease(id); }
} // namespace

Gpu::Gpu(base::Executor &executor, const Mmio &mmio, base::Device access, uint16_t deviceId,
         uint8_t revision)
    : access_(std::move(access)), deviceId_(deviceId), revision_(revision), ggtt_(mmio),
      memory_(access_, ggtt_), primary_(executor, mmio, Gt::Kind::kPrimary),
      media_(executor, mmio, Gt::Kind::kMedia) {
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

  primaryGuc_ = std::make_unique<Guc>(primary_, memory_, *firmware_, *image_, deviceId_, revision_);
  mediaGuc_ = std::make_unique<Guc>(media_, memory_, *firmware_, *image_, deviceId_, revision_);
  if (!(co_await startGt(primary_, *primaryGuc_)) || !(co_await startGt(media_, *mediaGuc_))) {
    co_return false;
  }
  base::logInfo("GPU: both GuCs run and communicate.");
  co_return true;
}

// The GuC's first load, as xe_uc_init_hwconfig and xe_guc_min_load_for_hwconfig make it: with the
// GT domain awake, a minimal ADS, the hardware configuration read from the primary GT's, and the
// command transport buffers enabled.
base::Async<bool> Gpu::startGt(Gt &gt, Guc &guc) {
  if (!guc.allocate()) {
    co_return false;
  }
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
} // namespace desktop::intel_gpu
