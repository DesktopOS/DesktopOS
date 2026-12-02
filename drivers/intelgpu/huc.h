/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The HuC
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "gt.h"
#include "guc.h"
#include "guc_firmware.h"
#include "memory.h"

#include <base/async.h>
#include <memory>

namespace desktop::intel_gpu {

// The media GT's HuC, the microcontroller the video engines hand work to that is not theirs, such
// as bit rate control, as xe_huc loads it: its code copied into the WOPCM by the DMA engine before
// the GuC's full load, then authenticated by the GuC once the GuC runs. xe has the GSC authenticate
// it a second time, for protected content, which the driver does not offer. See
// README.md#the-huc.
class Huc {
public:
  // The firmware in memory the GPU reads through the GGTT, which the GuC reads its signature from.
  // Null after logging.
  static std::unique_ptr<Huc> create(Gt &gt, Memory &memory, HucFirmware firmware);

  // xe_huc_upload: the header and code into the bottom of the WOPCM, below the GuC's. After the
  // GuC's reset and before its upload, with the GT domain awake. False after logging.
  base::Async<bool> transfer();

  // xe_huc_auth by the GuC: `guc`, running, asked to check the signature, and the HuC's status
  // register waited on until it says the code may run. False after logging.
  base::Async<bool> authenticate(Guc &guc);

  // Whether the GuC has authenticated it, which clients ask for as xe's UC_FW_VERSION query.
  bool running() const { return running_; }
  const HucFirmware &firmware() const { return firmware_; }

private:
  Huc(Gt &gt, HucFirmware firmware, std::unique_ptr<Buffer> image)
      : gt_(gt), firmware_(std::move(firmware)), image_(std::move(image)) {}

  Gt &gt_;
  HucFirmware firmware_;
  std::unique_ptr<Buffer> image_;
  bool running_ = false;
};
} // namespace desktop::intel_gpu
