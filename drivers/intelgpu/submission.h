/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Running jobs on a GT's engines through its GuC
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../gpuservice/usage.h"
#include "gt.h"
#include "gt_setup.h"
#include "guc.h"
#include "lrc.h"
#include "memory.h"
#include "vm.h"

#include <array>
#include <base/async.h>
#include <base/clock.h>
#include <base/executor.h>
#include <base/waiters.h>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace desktop::intel_gpu {

class Submission;

// One context on one engine, which the GuC schedules: xe's exec queue of width one. A queue in a
// VM runs its batches through the VM's page tables; one without (the driver's kernel queues) runs
// them from the GGTT. Jobs finish in order, each recording its sequence number in the queue's
// sequence page and raising the engine's user interrupt.
class Queue {
public:
  ~Queue();

  // Writes a job starting `batch` (an address in the queue's VM, or the GGTT without one) into the
  // ring and has the GuC schedule it, registering the context with it first (register_exec_queue,
  // then submit_exec_queue). The job's sequence number, or nothing after logging where the queue is
  // lost or its ring is full.
  std::optional<uint32_t> submit(uint64_t batch);

  // Waits up to `limit` for job `seqno` to finish. False after logging, as for a lost queue.
  base::Async<bool> wait(uint32_t seqno, std::chrono::milliseconds limit);

  // Has the GuC stop scheduling the context and forget it, waiting for both answers
  // (disable_scheduling_deregister). False after logging; the queue is unusable either way. A
  // queue destroyed while the GuC may still hold its context keeps its memory, which is leaked.
  // After a GT reset the GuC holds no context, so there is nothing to ask.
  base::Async<bool> retire();

  // Whether the ring has room for another job.
  bool hasRoom() const;

  // The last job finished, and the last submitted.
  uint32_t completed() const;
  uint32_t submitted() const { return seqno_; }
  bool finished(uint32_t seqno) const;
  bool lost() const { return lost_; }

  const gt::Engine &engine() const { return engine_; }
  // The program whose work the queue runs, as BackendContext::owner names it; empty for the
  // driver's own.
  const std::string &owner() const { return owner_; }
  // Whether the driver made it for its own work rather than a client's.
  bool kernel() const { return kernel_; }
  uint16_t gucId() const { return gucId_; }
  Vm *vm() const { return vm_; }
  // The context image, from its status page, as the hardware last saved it.
  std::span<const uint8_t> image() const;

private:
  friend class Submission;
  Queue(Submission &submission, const gt::Engine &engine, Vm *vm, std::unique_ptr<Buffer> context,
        std::unique_ptr<Buffer> seqnos, uint16_t gucId, uint32_t priority, std::string owner,
        bool kernel, uint64_t serial);
  void writeRing(std::span<const uint32_t> dwords);
  uint32_t statusPage() const;
  uint32_t registers() const;
  // The context's timestamp as its image holds it, or as the engine counts it where the context
  // is running (xe_lrc_timestamp). Nothing where the engine could not be woken.
  std::optional<uint32_t> ticks() const;
  // As a GT reset starts: nothing registered with the GuC any more.
  void forget();
  // Once the GT is reset, for a context that ran: made to start at its ring's tail, past any job
  // the reset dropped, with the timestamp its last counted job ended at, since the hardware may
  // not have saved it before the reset.
  void rewind();

  Submission &submission_;
  const gt::Engine &engine_;
  Vm *vm_;
  // The VM's mapping count when this context's last job was written.
  uint32_t flushes_ = 0;
  lrc::Layout layout_;
  std::unique_ptr<Buffer> context_;
  std::unique_ptr<Buffer> seqnos_;
  uint16_t gucId_;
  // The GuC's priority for the context (GUC_CLIENT_PRIORITY_*).
  uint32_t priority_;
  std::string owner_;
  bool kernel_;
  // Which queue this is, so a task that outlives it does not take a later queue with its GuC ID
  // for it.
  uint64_t serial_;
  uint32_t tail_ = 0;
  uint32_t seqno_ = 0;
  // The last job Submission::account counted, and the context's timestamp as it finished.
  uint32_t accounted_ = 0;
  uint32_t accountedTicks_ = 0;
  bool registered_ = false;
  bool enabled_ = false;
  bool pendingEnable_ = false;
  bool pendingDisable_ = false;
  bool deregistered_ = false;
  bool lost_ = false;
  // The watchdog's view of the oldest unfinished job: its sequence number, when it is next checked,
  // and the context's timestamp at the last check.
  uint32_t watched_ = 0;
  base::MonotonicClock::time_point checkAt_;
  std::optional<uint32_t> sampledTicks_;
};

// A GT's submission through its GuC: the GuC's IDs for the driver's contexts, the notices the GuC
// sends about them, the engines' user interrupts, and the default context of each engine class,
// which new contexts start from and the GuC restores after an engine reset.
class Submission {
public:
  Submission(base::Executor &executor, Gt &gt, Guc &guc, Memory &memory, const gt::Setup &setup);
  ~Submission();

  // A queue on `engine` (one of the setup's), its context made from the class's default image, or
  // from an empty one before the default is recorded. Null after logging.
  // The GuC's priorities (GUC_CLIENT_PRIORITY_*): the driver's own queues', then those xe gives
  // clients' high, normal and low priority queues.
  static constexpr uint32_t kPriorityKmdHigh = 0;
  static constexpr uint32_t kPriorityHigh = 1;
  static constexpr uint32_t kPriorityKmdNormal = 2;
  static constexpr uint32_t kPriorityNormal = 3;

  // `client` names the program a client's queue runs the work of; the driver's own have none.
  std::unique_ptr<Queue> createQueue(const gt::Engine &engine, Vm *vm = nullptr,
                                     uint32_t priority = kPriorityKmdHigh,
                                     std::optional<std::string> client = std::nullopt);

  // Runs `dwords` once on `engine` in `vm`: copied into pages mapped read-only at `address`, run by
  // a queue made for it, and unmapped once it finished. False after logging.
  base::Async<bool> runInVm(Vm &vm, const gt::Engine &engine, std::span<const uint32_t> dwords,
                            uint64_t address);

  // xe_gt_record_default_lrcs, then guc_golden_lrc_populate: for the first engine of each class,
  // the engine's context settings run in a new context, a second context run so the hardware saves
  // the first, and the first's image kept as the class's default and copied into the GuC's ADS.
  // The GuC must communicate. False after logging.
  base::Async<bool> recordDefaultContexts();

  // Runs a batch storing a value on every engine and checks each value landed, logging how long
  // each took. False after logging.
  base::Async<bool> checkEngines();

  // An engine's interrupt, with the bits it raised.
  void engineInterrupt(unsigned engineClass, unsigned instance, uint16_t bits);

  // Each engine's ring as Gpu.powerSample names it ("graphics ring", "copy ring 2"), the jobs its
  // queues hold that have not finished, and what it did, counted up to now. An engine's ring is the
  // work of every queue on it, which the GuC switches between. Each job is counted as the context
  // time it took (RING_CTX_TIMESTAMP's, as lrc::kEndTimestamp holds it), so work the GuC switched
  // away from is not counted, nor time a job waited behind another context's.
  struct Ring {
    const char *name;
    uint32_t pending;
    const gpuservice::RingUse *use;
  };
  std::vector<Ring> rings();
  // A message from the GuC; true where it was one about submission.
  bool handleMessage(std::span<const uint32_t> message);

  // Called when a client's work hung, with its program, whether the GuC reset its context or the
  // driver took it off the engine.
  std::function<void(const std::string &application)> onHang;
  // Called when the GT needs a reset (xe_gt_reset_async), with why. No program is blamed for it: a
  // client's hang that leads to one was reported to onHang already.
  std::function<void(std::string why)> onResetNeeded;

  // Before a GT reset (guc_exec_queue_stop for every queue): submissions refused, each queue's
  // finished jobs counted, the queues with unfinished jobs lost, and every queue's registration
  // forgotten, since the reset drops the GuC's. How many queues were lost.
  size_t stop();
  // Once the GuC runs again after the reset, before it is configured: each queue's context
  // rewound, each recorded default context given to the GuC again (guc_golden_lrc_populate), and
  // submissions taken again; the queues left register as they next submit. False after logging.
  bool restart();

private:
  friend class Queue;
  bool post(std::span<const uint32_t> action, const char *what);
  void release(Queue &queue);
  // A job went to `queue`'s engine.
  void started(const Queue &queue);
  // Counts the jobs each queue finished since it was last counted, then marks the engines whose
  // queues all emptied.
  void account();
  void count(Queue &queue);
  void settle();
  base::Task wakeAt(base::MonotonicClock::time_point when);
  // The watchdog, while any queue holds unfinished jobs: each queue's oldest is checked once it has
  // been the oldest for kJobTimeout, and again each kJobTimeout after (check).
  base::Task watch();
  void check(Queue &queue, base::MonotonicClock::time_point now);
  // A client's queue whose job hung, lost and taken off its engine (ban).
  base::Task ban(uint16_t gucId, uint64_t serial);
  // The queue with `gucId` if it is still the one with `serial`.
  Queue *find(uint16_t gucId, uint64_t serial) const;
  // Logs the registers the GuC captures of `queue`'s engine, read now (a manual capture).
  void logEngine(const Queue &queue);
  void needReset(std::string why);
  void pageFault(std::span<const uint32_t> descriptor);
  // Copies `bytes` into a new GGTT buffer for a batch. Null after logging.
  std::unique_ptr<Buffer> batch(std::span<const uint32_t> dwords, const char *name);
  base::Async<bool> run(Queue &queue, uint64_t batch, const char *what);
  // Keeps a buffer a job that did not finish may still read, for as long as the driver runs.
  void keep(std::unique_ptr<Buffer> buffer);

  base::Executor &executor_;
  Gt &gt_;
  Guc &guc_;
  Memory &memory_;
  const gt::Setup &setup_;
  base::Waiters changed_;
  std::map<uint16_t, Queue *> queues_;
  std::vector<uint16_t> freeIds_;
  uint16_t nextId_ = 0;
  uint64_t nextSerial_ = 1;
  // Whether the watchdog runs, and whether a GT reset is under way.
  bool watching_ = false;
  bool resetting_ = false;
  // Each class's default context image, from its status page; empty until recorded.
  std::array<std::vector<uint8_t>, 6> defaults_;
  std::vector<std::unique_ptr<Buffer>> kept_;
  // What each of the setup's engines did, in its order: its ring's name, whether its queues held
  // work when last counted, and whose work was counted last.
  struct EngineUse {
    std::string name;
    gpuservice::RingUse use;
    bool busy = false;
    std::string last;
  };
  std::vector<EngineUse> uses_;
  EngineUse &use(const gt::Engine &engine) { return uses_[&engine - setup_.engines.data()]; }
  // The rate RING_CTX_TIMESTAMP counts at.
  uint32_t referenceHz_ = 0;
  static constexpr unsigned kLoggedFaults = 16;
  unsigned loggedFaults_ = 0;
};
} // namespace desktop::intel_gpu
