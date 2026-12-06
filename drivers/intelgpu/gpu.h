/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The GPU's GTs
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../gpuservice/backend.h"
#include "../gpuservice/server.h"
#include "../sensors/sensors.h"
#include "ccs.h"
#include "gt.h"
#include "gt_setup.h"
#include "guc.h"
#include "huc.h"
#include "interrupts.h"
#include "memory.h"
#include "present.h"
#include "submission.h"
#include "vm.h"

#include <array>
#include <base/clock.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/vmar.h>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace desktop::intel_gpu {

class XeBackend;

// The GPU beside the display: its two GTs, their GuCs, the memory they share and the interrupt
// they report through, brought up after the panel is lit so the screen never waits for them. G5
// in drivers/xps13-proposal.md; see drivers/intelgpu/README.md#the-gt for what runs so far.
class Gpu {
public:
  // `configuration` maps the function's configuration space, writable, for its message interrupt;
  // the pageset and reservation keep it mapped. Clients' buffers are presented on `display`, which
  // must outlive this.
  Gpu(base::Executor &executor, const Mmio &mmio, Presenting &display, base::Device access,
      base::Pageset configPages, base::Vmar configMapping, volatile uint8_t *configuration,
      uint16_t deviceId, uint8_t revision);

  ~Gpu();

  // Brings the GTs up as far as the driver goes, logging each step and stopping at the first that
  // fails, and then serves clients the xe native context. Nothing the display does depends on it.
  base::Async<bool> start();

  // The GPU service, once start has succeeded, or null.
  gpuservice::Server *server() { return server_.get(); }

  // What limits each GT's speed now, for the device's sensors, once start has succeeded.
  std::vector<sensors::Reading> sensorReadings() const;

  // What the xe native context needs of the GTs once they run.
  base::Executor &executor() { return executor_; }
  Memory &memory() { return memory_; }
  Presenting &display() { return display_; }
  const std::array<gt::Facts, 2> &facts() const { return facts_; }
  const std::array<gt::Setup, 2> &setups() const { return setups_; }
  Submission &submission(unsigned gt) { return *submissions_[gt]; }
  std::vector<Guc *> gucs() { return {primaryGuc_.get(), mediaGuc_.get()}; }
  uint32_t nextAsid() { return nextAsid_++; }
  std::span<const uint32_t> hwconfig() const { return primaryGuc_->hwconfig(); }
  // The GuC's submission interface version, major << 16 | minor << 8 | patch.
  uint32_t submissionVersion() const;
  uint16_t deviceId() const { return deviceId_; }
  uint8_t revision() const { return revision_; }
  // The GT timestamp's frequency in Hz, and the primary GT's EUs per DSS.
  uint32_t referenceClock() const { return referenceClock_; }
  uint32_t euMask() const { return euMask_; }
  // `engine`'s 64-bit timestamp (RING_TIMESTAMP), read with its domains awake, on GT `gt`.
  std::optional<uint64_t> timestamp(unsigned gt, const gt::Engine &engine);
  // What clears flat CCS, where clients may compress: firmware set flat CCS up, the clear works,
  // and intelgpu.compression=0 is not on the command line. Null where nothing is compressed.
  FlatCcs *flatCcs() const { return ccs_.get(); }
  // The media GT's HuC where its firmware is installed and uploaded; whether it runs is its own.
  const Huc *huc() const { return huc_.get(); }

  // Around a suspend to idle, through which the GuCs manage the GTs' power as they do awake: logs
  // how long each GT slept. A GT that did not keeps the processor package out of its deep states.
  void suspending();
  void resumed();

private:
  // The HuC's firmware, where it is installed and is a HuC this driver loads; nothing else after
  // logging, the GPU going on without it.
  void readHucFirmware();
  base::Async<bool> loadMinimal(Gt &gt, Guc &guc);
  base::Async<bool> loadFull(Gt &gt, Guc &guc);
  base::Async<bool> loadGuc(Gt &gt, Guc &guc);
  bool setUp(Gt &gt);
  // A client's work hung on a GT: counted against its program, which is no longer served after
  // more than kHangLimit hangs in kHangWindow.
  void hung(const std::string &application);
  // Starts GT `index`'s reset unless one is under way or the GPU is no longer served.
  void requestReset(unsigned index, std::string why);
  base::Task recover(unsigned index, std::string why);
  base::Async<bool> resetGt(unsigned index);
  // Every client's context lost and no more made, after logging why.
  void stopServing(const char *why);
  bool readFacts(Gt &gt);
  void enableEngineInterrupts(Gt &gt);
  base::Async<bool> checkVm();
  base::Async<bool> startCompression();
  base::Async<bool> checkNative();
  void onInterrupt(const Interrupts::Source &source);
  // Gpu.powerSample's answer and Gpu.powerReport's text, once clients are served.
  void powerSample(::Gpu::PowerSampleResults::Builder results);
  std::string powerReport();

  base::Executor &executor_;
  const Mmio &mmio_;
  Presenting &display_;
  base::Device access_;
  base::Pageset configPages_;
  base::Vmar configMapping_;
  volatile uint8_t *configuration_;
  uint16_t deviceId_;
  uint8_t revision_;
  Ggtt ggtt_;
  Memory memory_;
  Interrupts interrupts_;
  bool interruptsStarted_ = false;
  Gt primary_;
  Gt media_;
  std::optional<GucFirmware> firmware_;
  std::unique_ptr<Buffer> image_;
  std::unique_ptr<Guc> primaryGuc_;
  std::unique_ptr<Guc> mediaGuc_;
  std::optional<HucFirmware> hucFirmware_;
  std::unique_ptr<Huc> huc_;
  // What each GT reports of itself and what xe's rules set up from it: the primary GT's first.
  std::array<gt::Facts, 2> facts_;
  std::array<gt::Setup, 2> setups_;
  // Each GT's submission through its GuC, once its GuC runs fully.
  std::array<std::unique_ptr<Submission>, 2> submissions_;
  std::unique_ptr<FlatCcs> ccs_;
  // The next VM's address space ID; xe hands them out from 1.
  uint32_t nextAsid_ = 1;
  uint32_t referenceClock_ = 0;
  uint32_t euMask_ = 0;
  // The GPU service and its backend, once both GTs run.
  std::unique_ptr<gpuservice::Device> service_;
  std::unique_ptr<XeBackend> backend_;
  std::unique_ptr<gpuservice::Server> server_;
  // Each GT's engines' hardware status pages, which RING_HWS_PGA names, in the setup's order.
  std::array<std::vector<std::unique_ptr<Buffer>>, 2> statusPages_;
  // The hangs of the last kHangWindow: when, the program whose work hung (empty for a GT reset no
  // program is blamed for) and whether it was a GT reset; each GT's reset under way; how many GTs
  // are being reset, which holds the clients; and how many GT resets there have been.
  struct Hang {
    base::MonotonicClock::time_point at;
    std::string application;
    bool reset = false;
  };
  std::vector<Hang> hangs_;
  std::array<bool, 2> resetting_{};
  unsigned holding_ = 0;
  uint64_t resetCount_ = 0;
  unsigned loggedEngineInterrupts_ = 0;
  // Each GT's sleep counter (gt::kRc6Residency, kMediaMc6Residency) as powerReport last read it,
  // first when clients were first served.
  struct Slept {
    uint32_t counter = 0;
    base::MonotonicClock::time_point at;
  };
  std::array<Slept, 2> slept_;
  // The same counters as suspending read them, or nothing while the machine is awake.
  std::optional<std::array<uint32_t, 2>> asleep_;
};
} // namespace desktop::intel_gpu
