/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The GuC
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "gt.h"
#include "guc_abi.h"
#include "guc_firmware.h"
#include "memory.h"

#include <array>
#include <base/async.h>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace desktop::intel_gpu {

// One GT's GuC, from its firmware's upload to its messages: the part of xe_guc, xe_uc_fw,
// xe_guc_ads, xe_guc_hwconfig and xe_guc_ct this phase uses.
class Guc {
public:
  Guc(Gt &gt, Memory &memory, const GucFirmware &firmware, const Buffer &image, uint16_t deviceId,
      uint8_t revision)
      : gt_(gt), memory_(memory), firmware_(firmware), image_(image), deviceId_(deviceId),
        revision_(revision) {}

  // The GuC's own memory: its log, ADS and command transport buffers. False after logging.
  bool allocate();

  // Uploads the firmware with a minimal ADS, which lets it start and answer messages but not
  // schedule, as xe_guc_min_load_for_hwconfig does, and waits for it to say it is ready. The GT
  // domain must be awake. False after logging the GuC's status.
  base::Async<bool> loadMinimal();

  // Sends a request over the message registers and waits for its answer, as
  // xe_guc_mmio_send_recv does, retrying while the GuC asks. The answer's DATA0 on success,
  // otherwise nothing after logging. `response`, when given, gets the four reply registers.
  base::Async<std::optional<uint32_t>> send(std::span<const uint32_t> request,
                                            std::array<uint32_t, 4> *response = nullptr);

  // Reads the hardware configuration table the primary GT's GuC keeps (GET_HWCONFIG), and logs
  // it as xe's debugfs prints it. False after logging.
  base::Async<bool> readHwconfig();

  // Registers the command transport buffers with self-configuration KLVs and enables them
  // (CONTROL_CTB), as guc_ct_enable does. False after logging.
  base::Async<bool> enableCommunication();

  const std::vector<uint32_t> &hwconfig() const { return hwconfig_; }

  // The CT buffer's layout: both descriptors, then each direction's ring.
  static constexpr size_t kH2gDescriptor = 0;
  static constexpr size_t kG2hDescriptor = 0x800;
  static constexpr size_t kH2gRing = 0x1000;
  static constexpr size_t kH2gRingSize = 16 * 1024;
  static constexpr size_t kG2hRing = kH2gRing + kH2gRingSize;
  static constexpr size_t kG2hRingSize = 128 * 1024;
  static constexpr size_t kCtbSize = kG2hRing + kG2hRingSize;

private:
  // The steps of an upload, in __xe_guc_upload's order.
  bool checkWopcm();
  void populateMinimalAds();
  base::Async<bool> raiseFrequency();
  void writeParameters(const GucParameters &parameters);
  base::Async<bool> transfer();
  base::Async<bool> waitForReady();
  void logLoadFailure(uint32_t status);
  base::Async<bool> selfConfig(uint16_t key, uint16_t length, uint64_t value);

  Gt &gt_;
  Memory &memory_;
  const GucFirmware &firmware_;
  const Buffer &image_;
  uint16_t deviceId_;
  uint8_t revision_;
  std::unique_ptr<Buffer> log_;
  std::unique_ptr<Buffer> ads_;
  std::unique_ptr<Buffer> ctb_;
  std::unique_ptr<Buffer> hwconfigBuffer_;
  std::vector<uint32_t> hwconfig_;
  unsigned rp0_ = 0;
};

} // namespace desktop::intel_gpu
