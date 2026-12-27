/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The GuC
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "capture.h"
#include "ct.h"
#include "gt.h"
#include "gt_setup.h"
#include "guc_abi.h"
#include "guc_firmware.h"
#include "memory.h"

#include <array>
#include <base/async.h>
#include <base/executor.h>
#include <base/waiters.h>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace desktop::intel_gpu {

class Huc;

// One GT's GuC, from its firmware's upload to its messages: the part of xe_guc, xe_uc_fw,
// xe_guc_ads, xe_guc_hwconfig and xe_guc_ct this phase uses.
class Guc {
public:
  Guc(base::Executor &executor, Gt &gt, Memory &memory, const GucFirmware &firmware,
      const Buffer &image, uint16_t deviceId, uint8_t revision)
      : executor_(executor), gt_(gt), memory_(memory), firmware_(firmware), image_(image),
        deviceId_(deviceId), revision_(revision), invalidated_(executor) {}

  // The GuC's own memory: its log, ADS, command transport, SLPC and scratch buffers. False after
  // logging.
  bool allocate();

  // Uploads the firmware with a minimal ADS, which lets it start and answer messages but not
  // schedule, as xe_guc_min_load_for_hwconfig does, and waits for it to say it is ready. The GT
  // domain must be awake. False after logging the GuC's status.
  base::Async<bool> loadMinimal();

  // The full load, as xe_uc_load_hw makes it after the GT is set up: the GuC reset, the full ADS
  // (the engines, their register lists, the golden contexts' places, the page fault queues, the
  // workaround KLVs), `huc`'s upload where there is one, the parameters with SLPC and the
  // scheduler, and the upload, for the GT `facts` describe and `setup` sets up, which must outlive
  // the GuC. Every domain must be awake. A HuC that fails to upload is logged and left;
  // `hucUploaded` says whether it was uploaded.
  base::Async<bool> loadFull(const gt::Facts &facts, const gt::Setup &setup, Huc *huc,
                             bool &hucUploaded);

  // Sends a request over the message registers and waits for its answer, as
  // xe_guc_mmio_send_recv does, retrying while the GuC asks. The answer's DATA0 on success,
  // otherwise nothing after logging. `response`, when given, gets the four reply registers.
  base::Async<std::optional<uint32_t>> send(std::span<const uint32_t> request,
                                            std::array<uint32_t, 4> *response = nullptr);

  // Reads the hardware configuration table the primary GT's GuC keeps (GET_HWCONFIG), and logs
  // it as xe's debugfs prints it. False after logging.
  base::Async<bool> readHwconfig();

  // xe_guc_enable_communication: the GuC's interrupt unmasked, the command transport buffers
  // registered with self-configuration KLVs and enabled (CONTROL_CTB), and any message it left in
  // SOFT_SCRATCH(15) read. False after logging.
  base::Async<bool> enableCommunication();

  // The rest of xe_guc_post_load_init, after the golden contexts: the opt-in features and, on the
  // primary GT, the render and compute yield policy, each a request the GuC answers.
  base::Async<bool> configure();

  // xe_guc_pc_start: SLPC reset with its shared data, then running between the GT's fused
  // minimum and maximum with DCC off, IBC version 3 on the primary GT, the compute strategy and
  // the base power profile. Then xe_guc_rc_enable: RC6 under the GuC's control. False after
  // logging.
  base::Async<bool> startPowerManagement();
  // The GT's fused lowest and highest frequencies, as ratios of 50/3 MHz, once SLPC runs.
  unsigned rpn() const { return rpn_; }
  unsigned rp0() const { return rp0_; }

  // xe_guc_auth_huc: the GuC asked to check the HuC's signature at GGTT address `signature`, which
  // it answers once it has started checking. False after logging.
  base::Async<bool> authenticateHuc(uint32_t signature);

  // The GuC's interrupt bits: its messages, and its first software interrupt.
  void interrupt(uint16_t bits);

  // send_tlb_inval_ggtt once submission is enabled (after configure): the GuC asked to invalidate
  // its own and the engines' GGTT translations, in order with what is sent to it after, and again
  // where it drops the request. False before then, or where the request could not be sent, for the
  // GT's registers to do it instead.
  bool invalidateGgtt();

  // send_tlb_inval_asid_ppgtt: the GuC asked to invalidate the engines' translations of
  // [start, end) in the VM with `asid`, rounded out as xe rounds a selective invalidation, and
  // waited for until it answers. False after logging.
  base::Async<bool> invalidateVm(uint32_t asid, uint64_t start, uint64_t end);

  // guc_golden_lrc_populate for one engine class: its default context image, from its status page,
  // copied to the place the ADS gives the GuC, which restores it after resetting an engine. False
  // after logging where the class has no place or the image does not fit it.
  bool writeGoldenContext(unsigned engineClass, std::span<const uint8_t> image);

  // Called for each message the GuC sends before it is logged as unknown; true where it was the
  // submission's.
  std::function<bool(std::span<const uint32_t> message)> onSubmissionMessage;

  // What the GuC captured of the engines as it reset the context with `gucId`, a line for each
  // capture of its group (the global registers, each engine class's, each engine's), taken so it is
  // reported once. Empty where it captured nothing for the context.
  std::vector<std::string> takeCapture(uint16_t gucId);

  // Logs the GuC's log once per boot, its state page and then its event and crash dump buffers in
  // base64, for Intel's decoder, saying `why`. Later calls do nothing.
  void dumpLog(const char *why);

  // Called when the GuC posted a crash dump or took an exception, after its log is dumped, with
  // which; it needs a GT reset, as xe resets the GT for either.
  std::function<void(const char *what)> onFailure;

  // Once its GT has been reset (xe_uc_stop): GGTT invalidations go through the GT's registers
  // again, those awaited are taken as done, since the reset dropped every translation, the command
  // transport is disabled, and what the GuC captured is dropped. A full load starts it again.
  void stop();

  const std::vector<uint32_t> &hwconfig() const { return hwconfig_; }
  CommandTransport &transport() { return *transport_; }

private:
  // The steps of an upload, in __xe_guc_upload's order.
  bool checkWopcm();
  base::Async<bool> reset();
  void populateMinimalAds();
  void populateAds();
  base::Async<bool> raiseFrequency();
  void writeParameters(const GucParameters &parameters);
  base::Async<bool> upload(bool full);
  base::Async<bool> transfer();
  base::Async<bool> waitForReady();
  void logLoadFailure(uint32_t status);
  base::Async<bool> selfConfig(uint16_t key, uint16_t length, uint64_t value);
  void handleScratchMessage();
  // A crash dump or an exception: logged, the log dumped, and onFailure called.
  void fail(const char *what);
  void handleMessage(std::span<const uint32_t> message);
  // guc_capture_prep_lists: the PF's capture lists in the ADS's capture area.
  void writeCaptureLists(const AdsLayout &layout);
  // __guc_capture_process_output: the capture buffer's groups between its read and sampled write
  // pointers kept, the read pointer moved past them, and the buffer given back to the GuC.
  void readCaptures(uint32_t status);
  // The engine a capture names, by its capture class and hardware instance.
  const char *engineName(unsigned captureClass, unsigned instance) const;
  base::Async<bool> slpcState(uint32_t state, std::chrono::milliseconds limit);
  bool slpcParameter(uint32_t id, uint32_t value);
  // Sends the invalidation `action` with the next sequence number, and awaits its answer. Its
  // number, or nothing where it could not be sent.
  std::optional<uint32_t> sendInvalidation(std::vector<uint32_t> &action);
  // Waits for the answer to `action`, sent as `seqno`, sending it again as long as there is none.
  // False after logging.
  base::Async<bool> finishInvalidation(std::vector<uint32_t> action, uint32_t seqno);
  base::Task followInvalidation(std::vector<uint32_t> action, uint32_t seqno);
  base::Task wakeAt(base::MonotonicClock::time_point when);

  base::Executor &executor_;
  Gt &gt_;
  Memory &memory_;
  const GucFirmware &firmware_;
  const Buffer &image_;
  uint16_t deviceId_;
  uint8_t revision_;
  std::unique_ptr<Buffer> log_;
  std::unique_ptr<Buffer> ads_;
  std::unique_ptr<Buffer> ctb_;
  std::unique_ptr<Buffer> slpc_;
  std::unique_ptr<Buffer> scratch_;
  std::unique_ptr<Buffer> faultQueues_;
  const gt::Facts *facts_ = nullptr;
  const gt::Setup *setup_ = nullptr;
  std::unique_ptr<Buffer> hwconfigBuffer_;
  std::unique_ptr<CommandTransport> transport_;
  std::vector<uint32_t> hwconfig_;
  unsigned rp0_ = 0;
  unsigned rpn_ = 0;
  unsigned loggedMessages_ = 0;
  // The groups the GuC captured that no reset took yet, the newest last; its capture buffer's full
  // count when last read; and whether its log was dumped.
  std::deque<capture::Group> captures_;
  uint32_t captureFullCount_ = 0;
  bool logDumped_ = false;
  // Whether the GuC schedules contexts (xe_guc_submit_enable), the last sequence number an
  // invalidation was sent with, and those awaiting an answer.
  bool submissionEnabled_ = false;
  uint32_t invalidationsSent_ = 0;
  std::set<uint32_t> invalidating_;
  base::Waiters invalidated_;
};

} // namespace desktop::intel_gpu
