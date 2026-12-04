/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The HuC
 *   Desktop Drivers
 **********************************************************/
#include "huc.h"

#include "gt_registers.h"

#include <base/log.h>
#include <chrono>
#include <cstring>

using namespace std::chrono_literals;

namespace desktop::intel_gpu {
namespace {
// xe's limits on the DMA and on the HuC's saying it may run.
constexpr auto kDmaTimeout = 100ms;
constexpr auto kAuthenticationTimeout = 100ms;
} // namespace

std::unique_ptr<Huc> Huc::create(Gt &gt, Memory &memory, HucFirmware firmware) {
  auto image = memory.allocate(firmware.bytes.size(), "HuC firmware");
  if (!image) {
    return nullptr;
  }
  std::memcpy(image->bytes(), firmware.bytes.data(), firmware.bytes.size());
  return std::unique_ptr<Huc>(new Huc(gt, std::move(firmware), std::move(image)));
}

base::Async<bool> Huc::transfer() {
  // The WOPCM below the GuC's offset is the HuC's.
  auto gucOffset = gt_.read(gt::kGucWopcmOffset) & gt::kGucWopcmOffsetMask;
  if (firmware_.transferSize() > gucOffset) {
    base::logError("%s: the HuC's %u bytes do not fit below the GuC's WOPCM at %08x.", gt_.name(),
                   firmware_.transferSize(), gucOffset);
    co_return false;
  }
  gt_.write(gt::kDmaAddress0Low, image_->ggtt() + firmware_.cssOffset);
  gt_.write(gt::kDmaAddress0High, gt::kDmaSpaceGgtt);
  gt_.write(gt::kDmaAddress1Low, 0);
  gt_.write(gt::kDmaAddress1High, gt::kDmaSpaceWopcm);
  gt_.write(gt::kDmaCopySize, firmware_.transferSize());
  gt_.write(gt::kDmaControl, gt::maskedEnable(gt::kDmaHucKernel | gt::kDmaStart));
  uint32_t control = 0;
  auto done = co_await gt_.poll(gt::kDmaControl, gt::kDmaStart, 0, kDmaTimeout, 1ms, &control);
  gt_.write(gt::kDmaControl, gt::maskedDisable(gt::kDmaHucKernel));
  if (!done) {
    base::logError("%s: the DMA of the HuC's firmware did not finish (DMA_CTRL %08x).", gt_.name(),
                   control);
    co_return false;
  }
  co_return true;
}

base::Async<bool> Huc::authenticate(Guc &guc) {
  running_ = false;
  if (!(co_await guc.authenticateHuc(image_->ggtt() + firmware_.signatureOffset()))) {
    co_return false;
  }
  uint32_t status = 0;
  if (!(co_await gt_.poll(gt::kHucKernelLoadInfo, gt::kHucLoadSuccessful, gt::kHucLoadSuccessful,
                          kAuthenticationTimeout, 1ms, &status))) {
    base::logError("%s: the GuC did not verify the HuC (status %08x).", gt_.name(), status);
    co_return false;
  }
  running_ = true;
  base::logInfo("%s: HuC %u.%u.%u runs, authenticated by the GuC (status %08x).", gt_.name(),
                firmware_.major, firmware_.minor, firmware_.patch, status);
  co_return true;
}
} // namespace desktop::intel_gpu
