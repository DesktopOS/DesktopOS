/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Running jobs on a GT's engines through its GuC
 *   Desktop Drivers
 **********************************************************/
#include "submission.h"

#include <atomic>
#include <base/clock.h>
#include <base/log.h>
#include <base/timer.h>
#include <bit>
#include <cstdio>
#include <cstring>
#include <string>

namespace desktop::intel_gpu {
namespace {
using namespace std::chrono_literals;

// The GuC's actions and notices about contexts (guc_actions_abi.h).
constexpr uint32_t kActionSchedContext = 0x1000;
constexpr uint32_t kActionSchedContextModeSet = 0x1001;
constexpr uint32_t kNoticeSchedContextModeDone = 0x1002;
constexpr uint32_t kNoticeContextReset = 0x1008;
constexpr uint32_t kNoticeEngineFailure = 0x1009;
constexpr uint32_t kActionUpdateContextPolicies = 0x100b;
constexpr uint32_t kActionRegisterContext = 0x4502;
constexpr uint32_t kActionDeregisterContext = 0x4503;
constexpr uint32_t kNoticeDeregisterContextDone = 0x4600;
constexpr uint32_t kNoticeMemoryCatError = 0x6000;
constexpr uint32_t kNoticePageFault = 0x6002;      // REPORT_PAGE_FAULT_REQ_DESC
constexpr uint32_t kActionPageFaultReply = 0x6003; // PAGE_FAULT_RES_DESC

constexpr uint32_t kContextDisable = 0;
constexpr uint32_t kContextEnable = 1;
constexpr uint32_t kRegistrationKmd = 1u << 0; // CONTEXT_REGISTRATION_FLAG_KMD, type normal

// The context policies xe gives a queue: its priority (the KMD's high one for the driver's own), a
// 1 ms time slice and a 640 ms preemption timeout (each engine class's defaults), and no
// frequency request.
constexpr uint16_t kPolicyExecutionQuantum = 0x2001;
constexpr uint16_t kPolicyPreemptionTimeout = 0x2002;
constexpr uint16_t kPolicyPriority = 0x2003;
constexpr uint16_t kPolicyFrequency = 0x2005;
constexpr uint32_t kTimesliceMicroseconds = 1000;
constexpr uint32_t kPreemptionTimeoutMicroseconds = 640 * 1000;

// How many jobs a ring holds at once: its size over the largest job (MAX_JOB_SIZE_BYTES).
constexpr uint32_t kMaxJobsInFlight = lrc::kRingSize / (74 * 4);

// How long the driver's own jobs and the GuC's answers about contexts may take.
constexpr auto kJobLimit = 1000ms;
constexpr auto kNoticeLimit = 5000ms;

// xe's job timeout (job_timeout_ms): how long a job may run, in its context's time, and how often
// the watchdog checks it once it is the oldest unfinished job of its queue. The watchdog looks
// every kWatchPeriod.
constexpr auto kJobTimeout = 5000ms;
constexpr auto kWatchPeriod = 1000ms;

constexpr uint32_t kGtUserInterrupt = 1u << 0;

// What the driver's batches in a VM are mapped with: write-back, coherent one way, as Mesa maps
// what it caches (its cached_coherent).
constexpr unsigned kBatchPat = 1;

const char *className(unsigned engineClass) {
  switch (engineClass) {
  case gt::kClassRender:
    return "render";
  case gt::kClassVideoDecode:
    return "video decode";
  case gt::kClassVideoEnhance:
    return "video enhancement";
  case gt::kClassCopy:
    return "copy";
  case gt::kClassCompute:
    return "compute";
  default:
    return "other";
  }
}

// What Gpu.powerSample calls an engine's ring: by its class, as the AMD driver names its own
// ("graphics ring"), and numbered where the GT has more than one engine of the class.
std::string ringName(const gt::Setup &setup, const gt::Engine &engine) {
  auto name = std::string(engine.engineClass == gt::kClassRender ? "graphics"
                                                                 : className(engine.engineClass)) +
              " ring";
  if (std::popcount(setup.mask(engine.engineClass)) > 1) {
    name += " " + std::to_string(engine.logicalInstance + 1);
  }
  return name;
}
} // namespace

Queue::Queue(Submission &submission, const gt::Engine &engine, Vm *vm,
             std::unique_ptr<Buffer> context, std::unique_ptr<Buffer> seqnos, uint16_t gucId,
             uint32_t priority, std::string owner, bool kernel, uint64_t serial)
    : submission_(submission), engine_(engine), vm_(vm), layout_(lrc::layout(engine.engineClass)),
      context_(std::move(context)), seqnos_(std::move(seqnos)), gucId_(gucId), priority_(priority),
      owner_(std::move(owner)), kernel_(kernel), serial_(serial) {
  if (vm_) {
    vm_->queues_.push_back(this);
  }
}

Queue::~Queue() {
  if (vm_) {
    std::erase(vm_->queues_, this);
  }
  if (registered_ && !deregistered_) {
    base::logWarning("%s: keeping %s's context %u, which the GuC may still hold.",
                     submission_.gt_.name(), engine_.name, gucId_);
    submission_.keep(std::move(context_));
    submission_.keep(std::move(seqnos_));
  }
  submission_.release(*this);
}

uint32_t Queue::statusPage() const {
  return context_->ggtt() + static_cast<uint32_t>(layout_.statusPage);
}

uint32_t Queue::registers() const {
  return context_->ggtt() + static_cast<uint32_t>(layout_.registers);
}

uint32_t Queue::completed() const { return seqnos_->read32(lrc::kSeqno); }

bool Queue::hasRoom() const { return seqno_ - completed() < kMaxJobsInFlight; }

bool Queue::finished(uint32_t seqno) const {
  return static_cast<int32_t>(completed() - seqno) >= 0;
}

std::span<const uint8_t> Queue::image() const {
  return {context_->bytes() + layout_.statusPage, gt::contextSize(engine_.engineClass)};
}

std::optional<uint32_t> Queue::ticks() const {
  auto stored = [this] {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    return context_->read32(layout_.registers + lrc::kTimestamp * 4);
  };
  auto ticks = stored();
  if (ticks != lrc::kContextActive) {
    return ticks;
  }
  auto &gt = submission_.gt_;
  auto domains = Gt::kDomainGt | engine_.domain;
  if (!gt.wake(domains)) {
    return std::nullopt;
  }
  auto live = gt.read(gt::ringContextTimestamp(engine_.base));
  gt.release(domains);
  // A context switched out since then saved a newer value than the register's.
  ticks = stored();
  return ticks != lrc::kContextActive ? ticks : live;
}

void Queue::forget() {
  registered_ = false;
  enabled_ = false;
  pendingEnable_ = false;
  pendingDisable_ = false;
  deregistered_ = false;
  watched_ = 0;
  sampledTicks_.reset();
}

void Queue::rewind() {
  // A context that never ran keeps its ring's first command, which enables arbitration.
  if (!seqno_) {
    return;
  }
  auto *registers = context_->at<uint32_t>(layout_.registers);
  registers[lrc::kRingHead] = tail_;
  registers[lrc::kRingTail] = tail_;
  registers[lrc::kTimestamp] = accountedTicks_;
  registers[lrc::kTimestampUpper] = 0;
  std::atomic_thread_fence(std::memory_order_seq_cst);
}

// xe_lrc_write_ring: the commands at the tail, wrapping at the ring's end, padded to a quadword
// with a no-op.
void Queue::writeRing(std::span<const uint32_t> dwords) {
  auto *ring = context_->at<uint32_t>(layout_.ring);
  constexpr uint32_t kDwords = lrc::kRingSize / 4;
  auto put = [&](uint32_t dword) {
    ring[tail_ / 4] = dword;
    tail_ = (tail_ + 4) & (lrc::kRingSize - 1);
  };
  for (auto dword : dwords) {
    put(dword);
  }
  if (dwords.size() & 1) {
    put(lrc::kNoop);
  }
  static_assert((kDwords & (kDwords - 1)) == 0);
}

std::optional<uint32_t> Queue::submit(uint64_t batch) {
  if (submission_.resetting_) {
    base::logError("%s: the GT is being reset; not submitting to %s's context %u.",
                   submission_.gt_.name(), engine_.name, gucId_);
    return std::nullopt;
  }
  if (lost_ || deregistered_) {
    base::logError("%s: %s's context %u is lost; not submitting.", submission_.gt_.name(),
                   engine_.name, gucId_);
    return std::nullopt;
  }
  if (seqno_ - completed() >= kMaxJobsInFlight) {
    base::logError("%s: %s's context %u has %u jobs in flight; not submitting another.",
                   submission_.gt_.name(), engine_.name, gucId_, kMaxJobsInFlight);
    return std::nullopt;
  }
  auto seqno = ++seqno_;
  auto status = statusPage();
  // xe_sched_job_arm: a job in a VM invalidates the engine's translations first where the VM has
  // scratch pages or was mapped since this context's last job.
  bool flushTlb = vm_ && (vm_->scratch() || (vm_->flushes() != flushes_));
  if (vm_) {
    flushes_ = vm_->flushes();
  }
  auto commands = lrc::emitJob(engine_.engineClass,
                               {.batch = batch,
                                .ppgtt = vm_ != nullptr,
                                .seqno = seqno,
                                .seqnoAddress = seqnos_->ggtt() + lrc::kSeqno,
                                .startSeqnoAddress = seqnos_->ggtt() + lrc::kStartSeqno,
                                .jobTimestampAddress = status + lrc::kJobTimestamp,
                                .endTimestampAddress = seqnos_->ggtt() + lrc::kEndTimestamp,
                                .flushTlb = flushTlb});
  writeRing(commands);
  // The ring's commands before the tail that publishes them, and the tail before the GuC hears.
  std::atomic_thread_fence(std::memory_order_seq_cst);
  context_->write32(layout_.registers + lrc::kRingTail * 4, tail_);
  std::atomic_thread_fence(std::memory_order_seq_cst);

  auto &submission = submission_;
  if (!registered_) {
    auto desc = lrc::descriptor(status, vm_ != nullptr);
    uint32_t registration[] = {kActionRegisterContext,
                               kRegistrationKmd,
                               gucId_,
                               engine_.gucClass,
                               1u << engine_.logicalInstance,
                               0, // no work queue: one context
                               0,
                               0,
                               0,
                               0,
                               static_cast<uint32_t>(desc),
                               static_cast<uint32_t>(desc >> 32)};
    uint32_t policies[] = {kActionUpdateContextPolicies,          gucId_,
                           guc::klv(kPolicyPriority, 1),          priority_,
                           guc::klv(kPolicyExecutionQuantum, 1),  kTimesliceMicroseconds,
                           guc::klv(kPolicyPreemptionTimeout, 1), kPreemptionTimeoutMicroseconds,
                           guc::klv(kPolicyFrequency, 1),         0};
    if (!submission.post(registration, "register a context") ||
        !submission.post(policies, "set a context's policies")) {
      lost_ = true;
      return std::nullopt;
    }
    registered_ = true;
  }
  if (!enabled_) {
    uint32_t enable[] = {kActionSchedContextModeSet, gucId_, kContextEnable};
    pendingEnable_ = true;
    enabled_ = true;
    if (!submission.post(enable, "enable a context's scheduling")) {
      lost_ = true;
      return std::nullopt;
    }
  } else {
    uint32_t schedule[] = {kActionSchedContext, gucId_};
    if (!submission.post(schedule, "schedule a context")) {
      lost_ = true;
      return std::nullopt;
    }
  }
  submission.started(*this);
  return seqno;
}

base::Async<bool> Queue::wait(uint32_t seqno, std::chrono::milliseconds limit) {
  auto deadline = base::MonotonicClock::now() + limit;
  submission_.executor_.spawn(submission_.wakeAt(deadline));
  while (!finished(seqno) && !lost_ && (base::MonotonicClock::now() < deadline)) {
    co_await submission_.changed_;
  }
  if (finished(seqno)) {
    co_return true;
  }
  auto registers = context_->at<uint32_t>(layout_.registers);
  base::logError("%s: %s's job %u %s (finished %u, started %u; the saved ring head %x, tail %x, "
                 "ours %x).",
                 submission_.gt_.name(), engine_.name, seqno,
                 lost_ ? "was lost" : "did not finish in time", completed(),
                 seqnos_->read32(lrc::kStartSeqno), registers[lrc::kRingHead],
                 registers[lrc::kRingTail], tail_);
  co_return false;
}

base::Async<bool> Queue::retire() {
  auto &submission = submission_;
  if (!registered_ || deregistered_) {
    co_return true;
  }
  auto deadline = base::MonotonicClock::now() + kNoticeLimit;
  submission.executor_.spawn(submission.wakeAt(deadline));
  // A context whose enabling is still unanswered is disabled once it is. A GT reset while waiting
  // forgets the registration, which leaves nothing to ask.
  while (registered_ && pendingEnable_ && (base::MonotonicClock::now() < deadline)) {
    co_await submission.changed_;
  }
  if (!registered_) {
    co_return true;
  }
  if (enabled_) {
    uint32_t disable[] = {kActionSchedContextModeSet, gucId_, kContextDisable};
    enabled_ = false;
    pendingDisable_ = true;
    if (!submission.post(disable, "disable a context's scheduling")) {
      co_return false;
    }
  }
  // Disabled here, or by the watchdog taking a hung context off its engine.
  while (registered_ && pendingDisable_ && (base::MonotonicClock::now() < deadline)) {
    co_await submission.changed_;
  }
  if (!registered_) {
    co_return true;
  }
  if (pendingDisable_) {
    base::logError("%s: the GuC did not confirm %s's context %u stopped.", submission.gt_.name(),
                   engine_.name, gucId_);
    co_return false;
  }
  uint32_t deregister[] = {kActionDeregisterContext, gucId_};
  if (!submission.post(deregister, "deregister a context")) {
    co_return false;
  }
  while (registered_ && !deregistered_ && (base::MonotonicClock::now() < deadline)) {
    co_await submission.changed_;
  }
  if (!registered_) {
    co_return true;
  }
  if (!deregistered_) {
    base::logError("%s: the GuC did not confirm it forgot %s's context %u.", submission.gt_.name(),
                   engine_.name, gucId_);
    co_return false;
  }
  co_return true;
}

Submission::Submission(base::Executor &executor, Gt &gt, Guc &guc, Memory &memory,
                       const gt::Setup &setup)
    : executor_(executor), gt_(gt), guc_(guc), memory_(memory), setup_(setup), changed_(executor),
      referenceHz_(gt::timestampHz(gt.read(gt::kRpmConfig0))) {
  guc_.onSubmissionMessage = [this](std::span<const uint32_t> message) {
    return handleMessage(message);
  };
  for (const auto &engine : setup_.engines) {
    uses_.push_back({.name = ringName(setup_, engine)});
  }
  if (!referenceHz_) {
    base::logWarning("%s: RPM_CONFIG0 names no reference clock; counting the engines' work at "
                     "19.2 MHz.",
                     gt_.name());
    referenceHz_ = 19200000;
  }
}

Submission::~Submission() { guc_.onSubmissionMessage = nullptr; }

bool Submission::post(std::span<const uint32_t> action, const char *what) {
  if (!guc_.transport().post(action)) {
    base::logError("%s: could not ask the GuC to %s.", gt_.name(), what);
    return false;
  }
  return true;
}

base::Task Submission::wakeAt(base::MonotonicClock::time_point when) {
  auto timer = base::Timer::create();
  timer.set(when);
  (void)co_await base::Awaitable(executor_, timer.handle());
  changed_.notify();
}

void Submission::release(Queue &queue) {
  count(queue);
  queues_.erase(queue.gucId_);
  settle();
  // An ID the GuC may still hold is not handed out again.
  if (!queue.registered_ || queue.deregistered_) {
    freeIds_.push_back(queue.gucId_);
  }
}

std::unique_ptr<Queue> Submission::createQueue(const gt::Engine &engine, Vm *vm, uint32_t priority,
                                               std::optional<std::string> client) {
  auto engineClass = engine.engineClass;
  auto layout = lrc::layout(engineClass);
  auto context = memory_.allocate(layout.size, "context");
  auto seqnos = memory_.allocate(4096, "context sequence numbers");
  if (!context || !seqnos) {
    return nullptr;
  }
  std::memset(context->bytes(), 0, layout.size);
  std::memset(seqnos->bytes(), 0, 4096);

  auto imageSize = gt::contextSize(engineClass);
  std::span<uint32_t> registers(context->at<uint32_t>(layout.registers),
                                (imageSize - lrc::kStatusPageSize) / 4);
  const auto &defaults = defaults_[engineClass];
  if (!defaults.empty()) {
    // xe_lrc_ctx_init: the default's registers and engine state, and a clean status page.
    std::memcpy(registers.data(), defaults.data() + lrc::kStatusPageSize,
                imageSize - lrc::kStatusPageSize);
  } else {
    lrc::emptyRegisters(engineClass, engine.base, registers);
  }
  auto base = context->ggtt();
  auto registerAddress = base + static_cast<uint32_t>(layout.registers);
  lrc::initRegisters(registers, base + static_cast<uint32_t>(layout.ring),
                     base + static_cast<uint32_t>(layout.workaroundBatch));
  auto workarounds = lrc::workaroundBatch(
      base + static_cast<uint32_t>(layout.statusPage) + lrc::kEngineId,
      registerAddress + lrc::kTimestamp * 4, registerAddress + lrc::kTimestampUpper * 4);
  std::memcpy(context->bytes() + layout.workaroundBatch, workarounds.data(),
              workarounds.size() * 4);
  if (vm) {
    lrc::setVm(registers, vm->rootEntry(), vm->asid());
  }

  uint16_t id = 0;
  if (!freeIds_.empty()) {
    id = freeIds_.back();
    freeIds_.pop_back();
  } else {
    id = nextId_++;
  }
  auto queue = std::unique_ptr<Queue>(
      new Queue(*this, engine, vm, std::move(context), std::move(seqnos), id, priority,
                client.value_or(std::string()), !client, nextSerial_++));
  // A new context's ring starts by allowing arbitration.
  uint32_t start[] = {lrc::arbitrationEnable()};
  queue->writeRing(start);
  queues_[id] = queue.get();
  return queue;
}

void Submission::keep(std::unique_ptr<Buffer> buffer) {
  if (buffer) {
    kept_.push_back(std::move(buffer));
  }
}

std::unique_ptr<Buffer> Submission::batch(std::span<const uint32_t> dwords, const char *name) {
  auto buffer = memory_.allocate(dwords.size_bytes(), name);
  if (buffer) {
    std::memset(buffer->bytes(), 0, buffer->size());
    std::memcpy(buffer->bytes(), dwords.data(), dwords.size_bytes());
    std::atomic_thread_fence(std::memory_order_seq_cst);
  }
  return buffer;
}

base::Async<bool> Submission::runInVm(Vm &vm, const gt::Engine &engine,
                                      std::span<const uint32_t> dwords, uint64_t address) {
  auto pages = memory_.allocatePages(dwords.size_bytes(), "batch");
  if (!pages) {
    co_return false;
  }
  std::memset(pages->bytes(), 0, pages->size());
  std::memcpy(pages->bytes(), dwords.data(), dwords.size_bytes());
  if (!vm.map(address, *pages, 0, pages->size(), kBatchPat, true)) {
    co_return false;
  }
  auto queue = createQueue(engine, &vm);
  if (!queue) {
    keep(std::move(pages));
    co_return false;
  }
  bool ran = co_await run(*queue, address, "VM");
  (void)co_await queue->retire();
  queue.reset();
  if (!ran || !(co_await vm.unmap(address, pages->size()))) {
    keep(std::move(pages));
    co_return false;
  }
  co_return true;
}

base::Async<bool> Submission::run(Queue &queue, uint64_t batch, const char *what) {
  auto seqno = queue.submit(batch);
  if (!seqno) {
    co_return false;
  }
  if (!(co_await queue.wait(*seqno, kJobLimit))) {
    base::logError("%s: %s's %s job did not finish.", gt_.name(), queue.engine().name, what);
    co_return false;
  }
  co_return true;
}

base::Async<bool> Submission::recordDefaultContexts() {
  auto nop = batch(lrc::nopBatch(), "no-op batch");
  if (!nop) {
    co_return false;
  }
  std::string classes;
  for (const auto &engine : setup_.engines) {
    auto engineClass = engine.engineClass;
    if (!defaults_[engineClass].empty()) {
      continue;
    }
    auto workarounds = batch(lrc::contextWorkaroundBatch(engine), "context workaround batch");
    auto queue = createQueue(engine);
    auto nopQueue = createQueue(engine);
    if (!workarounds || !queue || !nopQueue) {
      co_return false;
    }
    // Prime the context with the class's settings, then switch to another so the hardware saves
    // it.
    if (!(co_await run(*queue, workarounds->ggtt(), "context workaround")) ||
        !(co_await run(*nopQueue, nop->ggtt(), "context switch"))) {
      keep(std::move(workarounds));
      keep(std::move(nop));
      co_return false;
    }
    auto image = queue->image();
    defaults_[engineClass].assign(image.begin(), image.end());
    bool retired = (co_await nopQueue->retire()) && (co_await queue->retire());
    if (!retired) {
      co_return false;
    }
    if (!guc_.writeGoldenContext(engineClass, defaults_[engineClass])) {
      co_return false;
    }
    classes += std::string(classes.empty() ? "" : ", ") + className(engineClass);
  }
  base::logInfo("%s: recorded the default %s contexts and gave them to the GuC.", gt_.name(),
                classes.c_str());
  co_return true;
}

base::Async<bool> Submission::checkEngines() {
  auto scratch = memory_.allocate(4096, "engine check");
  if (!scratch) {
    co_return false;
  }
  std::memset(scratch->bytes(), 0, 4096);
  std::string report;
  bool passed = true;
  unsigned index = 0;
  for (const auto &engine : setup_.engines) {
    auto address = scratch->ggtt() + index * 4;
    uint32_t value = 0xc0de0000 | index;
    ++index;
    auto store = batch(lrc::storeBatch(address, value), "engine check batch");
    auto queue = createQueue(engine);
    if (!store || !queue) {
      co_return false;
    }
    auto started = base::MonotonicClock::now();
    bool ran = co_await run(*queue, store->ggtt(), "check");
    auto took = std::chrono::duration_cast<std::chrono::microseconds>(base::MonotonicClock::now() -
                                                                      started);
    (void)co_await queue->retire();
    if (!ran) {
      keep(std::move(store));
      passed = false;
      continue;
    }
    auto found = scratch->read32((index - 1) * 4);
    if (found != value) {
      base::logError("%s: %s ran its check, but stored %08x where %08x was asked for.", gt_.name(),
                     engine.name, found, value);
      passed = false;
      continue;
    }
    report += std::string(report.empty() ? "" : ", ") + engine.name + " in " +
              std::to_string(took.count()) + " us";
  }
  if (!report.empty()) {
    base::logInfo("%s: engines ran a batch through the GuC: %s.", gt_.name(), report.c_str());
  }
  if (!passed) {
    keep(std::move(scratch));
  }
  co_return passed;
}

void Submission::engineInterrupt(unsigned engineClass, unsigned instance, uint16_t bits) {
  (void)engineClass;
  (void)instance;
  if (bits & kGtUserInterrupt) {
    account();
    changed_.notify();
  }
}

void Submission::started(const Queue &queue) {
  auto &engine = use(queue.engine_);
  engine.use.submitted(queue.owner_, gpuservice::RingUse::Clock::now());
  engine.busy = true;
  if (!watching_) {
    watching_ = true;
    executor_.spawn(watch());
  }
}

Queue *Submission::find(uint16_t gucId, uint64_t serial) const {
  auto found = queues_.find(gucId);
  return ((found != queues_.end()) && (found->second->serial_ == serial)) ? found->second : nullptr;
}

base::Task Submission::watch() {
  while (true) {
    auto timer = base::Timer::create();
    timer.set(base::MonotonicClock::now() + kWatchPeriod);
    (void)co_await base::Awaitable(executor_, timer.handle());
    // Checking may lose a queue or ask for a reset, so the queues to check are found first.
    std::vector<std::pair<uint16_t, uint64_t>> holding;
    for (const auto &[id, queue] : queues_) {
      if (!queue->lost_ && (queue->seqno_ != queue->completed())) {
        holding.emplace_back(id, queue->serial_);
      }
    }
    if (holding.empty()) {
      watching_ = false;
      co_return;
    }
    if (resetting_) {
      continue;
    }
    auto now = base::MonotonicClock::now();
    for (auto [id, serial] : holding) {
      if (auto *queue = find(id, serial); queue && !resetting_) {
        check(*queue, now);
      }
    }
  }
}

// xe's check_timeout, from guc_exec_queue_timedout_job: a job the GuC never started means the GuC
// has stopped scheduling, which a GT reset recovers; one whose context's timestamp did not move
// since the last check, or that ran for the timeout (less 5% for the GuC's latency, as xe allows),
// hung. A hung job of the driver's own needs a reset too; a client's loses its queue.
void Submission::check(Queue &queue, base::MonotonicClock::time_point now) {
  auto oldest = queue.completed() + 1;
  if (oldest != queue.watched_) {
    queue.watched_ = oldest;
    queue.checkAt_ = now + kJobTimeout;
    queue.sampledTicks_.reset();
    return;
  }
  if (now < queue.checkAt_) {
    return;
  }
  queue.checkAt_ = now + kJobTimeout;
  char what[160];
  snprintf(what, sizeof(what), "%s's context %u%s%s, job %u", queue.engine_.name, queue.gucId_,
           queue.owner_.empty() ? "" : " of ", queue.owner_.c_str(), oldest);
  if (static_cast<int32_t>(queue.seqnos_->read32(lrc::kStartSeqno) - oldest) < 0) {
    needReset(std::string("the GuC did not start ") + what + " in 5 s");
    return;
  }
  auto ticks = queue.ticks();
  if (!ticks) {
    return;
  }
  std::string why;
  if (queue.sampledTicks_ && (*queue.sampledTicks_ == *ticks)) {
    why = std::string(what) + ", made no progress in 5 s";
  } else {
    queue.sampledTicks_ = *ticks;
    auto start = queue.context_->read32(queue.layout_.statusPage + lrc::kJobTimestamp);
    auto running = uint64_t{*ticks - start} * 1000 / referenceHz_;
    if (running * 105 / 100 < static_cast<uint64_t>(kJobTimeout.count())) {
      return;
    }
    why = std::string(what) + ", ran for " + std::to_string(running) + " ms";
  }
  if (queue.kernel_) {
    needReset(why);
    return;
  }
  base::logError("%s: %s; taking it off the engine.", gt_.name(), why.c_str());
  logEngine(queue);
  queue.lost_ = true;
  settle();
  changed_.notify();
  if (onHang) {
    onHang(queue.owner_);
  }
  executor_.spawn(ban(queue.gucId_, queue.serial_));
}

// The rest of guc_exec_queue_timedout_job: the context's scheduling disabled with the shortest
// preemption timeout (set_min_preemption_timeout), so the GuC preempts it at once and resets the
// engine where it will not yield. A GuC that does not answer within 5 s needs a GT reset.
base::Task Submission::ban(uint16_t gucId, uint64_t serial) {
  auto deadline = base::MonotonicClock::now() + kNoticeLimit;
  executor_.spawn(wakeAt(deadline));
  auto *queue = find(gucId, serial);
  while (queue && !resetting_ && queue->registered_ && queue->pendingEnable_ &&
         (base::MonotonicClock::now() < deadline)) {
    co_await changed_;
    queue = find(gucId, serial);
  }
  if (!queue || resetting_ || !queue->registered_) {
    co_return;
  }
  if (queue->pendingEnable_) {
    needReset("the GuC did not answer enabling context " + std::to_string(gucId));
    co_return;
  }
  if (queue->enabled_) {
    uint32_t policy[] = {kActionUpdateContextPolicies, gucId, guc::klv(kPolicyPreemptionTimeout, 1),
                         1};
    uint32_t disable[] = {kActionSchedContextModeSet, gucId, kContextDisable};
    queue->enabled_ = false;
    queue->pendingDisable_ = true;
    if (!post(policy, "shorten a context's preemption timeout") ||
        !post(disable, "disable a context's scheduling")) {
      needReset("could not ask the GuC to stop context " + std::to_string(gucId));
      co_return;
    }
  }
  while (queue && !resetting_ && queue->registered_ && queue->pendingDisable_ &&
         (base::MonotonicClock::now() < deadline)) {
    co_await changed_;
    queue = find(gucId, serial);
  }
  if (queue && !resetting_ && queue->registered_ && queue->pendingDisable_) {
    needReset("the GuC did not stop context " + std::to_string(gucId) + " in 5 s");
  }
}

void Submission::logEngine(const Queue &queue) {
  const auto &engine = queue.engine_;
  auto domains = Gt::kDomainGt | engine.domain;
  if (!gt_.wake(domains)) {
    return;
  }
  capture::Captured captured{.type = capture::kTypeInstance,
                             .captureClass = capture::captureClass(engine.engineClass),
                             .instance = engine.instance,
                             .gucId = queue.gucId_};
  for (const auto &reg : capture::list(capture::kTypeInstance, captured.captureClass)) {
    captured.values.emplace_back(engine.base + reg.offset, gt_.read(engine.base + reg.offset));
  }
  gt_.release(domains);
  base::logInfo("%s: %s now: %s", gt_.name(), engine.name, capture::describe(captured).c_str());
}

void Submission::needReset(std::string why) {
  if (resetting_) {
    return;
  }
  base::logError("%s: %s; the GT needs a reset.", gt_.name(), why.c_str());
  if (onResetNeeded) {
    onResetNeeded(std::move(why));
  }
}

size_t Submission::stop() {
  resetting_ = true;
  account();
  size_t lost = 0;
  for (auto &[id, queue] : queues_) {
    if (!queue->lost_ && (queue->seqno_ != queue->completed())) {
      base::logWarning("%s: %s's context %u%s%s loses %u unfinished jobs to the reset.", gt_.name(),
                       queue->engine_.name, queue->gucId_, queue->owner_.empty() ? "" : " of ",
                       queue->owner_.c_str(), queue->seqno_ - queue->completed());
      queue->lost_ = true;
      ++lost;
    }
    queue->forget();
  }
  settle();
  changed_.notify();
  return lost;
}

bool Submission::restart() {
  for (auto &[id, queue] : queues_) {
    queue->rewind();
  }
  for (unsigned engineClass = 0; engineClass < defaults_.size(); ++engineClass) {
    if (!defaults_[engineClass].empty() &&
        !guc_.writeGoldenContext(engineClass, defaults_[engineClass])) {
      return false;
    }
  }
  resetting_ = false;
  changed_.notify();
  return true;
}

void Submission::count(Queue &queue) {
  auto done = queue.completed();
  if (done == queue.accounted_) {
    return;
  }
  // The timestamp is written before the sequence number; one newer than the job read finished is
  // counted with it, and the next job with what is left.
  auto ticks = queue.seqnos_->read32(lrc::kEndTimestamp);
  auto held = std::chrono::nanoseconds(uint64_t{ticks - queue.accountedTicks_} * 1000000000ull /
                                       referenceHz_);
  auto &engine = use(queue.engine_);
  engine.use.worked(queue.owner_, done - queue.accounted_,
                    std::chrono::duration_cast<gpuservice::RingUse::Clock::duration>(held));
  engine.last = queue.owner_;
  queue.accounted_ = done;
  queue.accountedTicks_ = ticks;
}

void Submission::settle() {
  std::vector<bool> holding(uses_.size(), false);
  for (const auto &[id, queue] : queues_) {
    if (!queue->lost_ && (queue->seqno_ != queue->completed())) {
      holding[&queue->engine_ - setup_.engines.data()] = true;
    }
  }
  auto now = gpuservice::RingUse::Clock::now();
  for (size_t index = 0; index < uses_.size(); ++index) {
    if (uses_[index].busy && !holding[index]) {
      uses_[index].use.emptied(uses_[index].last, now);
      uses_[index].busy = false;
    }
  }
}

void Submission::account() {
  for (auto &[id, queue] : queues_) {
    count(*queue);
  }
  settle();
}

std::vector<Submission::Ring> Submission::rings() {
  account();
  std::vector<uint32_t> pending(uses_.size(), 0);
  for (const auto &[id, queue] : queues_) {
    if (!queue->lost_) {
      pending[&queue->engine_ - setup_.engines.data()] += queue->seqno_ - queue->completed();
    }
  }
  std::vector<Ring> all;
  for (size_t index = 0; index < uses_.size(); ++index) {
    all.push_back({uses_[index].name.c_str(), pending[index], &uses_[index].use});
  }
  return all;
}

// A page fault the GuC reports (xe_guc_pagefault_desc): the driver's VMs are not in fault mode, so
// it is never serviced. The reply says so (guc_ack_fault with an error), which has the engine
// raise a memory error for the context and the GuC reset it, rather than leave it waiting.
void Submission::pageFault(std::span<const uint32_t> descriptor) {
  if (descriptor.size() < 4) {
    base::logError("%s: the GuC reported a page fault in %zu dwords.", gt_.name(),
                   descriptor.size());
    return;
  }
  auto level = descriptor[0] & 0x7;
  auto engineInstance = (descriptor[0] >> 19) & 0x3f;
  auto engineClass = (descriptor[0] >> 25) & 0x7;
  auto data = (descriptor[0] >> 28) | ((descriptor[1] & 0xfff) << 4);
  auto asid = descriptor[1] >> 12;
  auto access = descriptor[2] & 0x3;
  auto type = (descriptor[2] >> 2) & 0x3;
  auto prefetch = (descriptor[2] >> 11) & 1;
  auto address = (uint64_t{descriptor[3]} << 32) | (descriptor[2] & 0xfffff000);
  static constexpr const char *kAccesses[] = {"read", "write", "atomic", "access"};
  static constexpr const char *kTypes[] = {"not present", "write to read-only",
                                           "atomic to non-atomic", "fault"};
  if (loggedFaults_++ < kLoggedFaults) {
    base::logError("%s: engine class %u instance %u faulted on a %s of %llx in VM %u (%s, at "
                   "level %u).",
                   gt_.name(), engineClass, engineInstance, kAccesses[access],
                   static_cast<unsigned long long>(address), asid, kTypes[type], level);
  }
  constexpr uint32_t kValid = 1u << 0;
  constexpr uint32_t kUnserviced = 1u << 1; // PFR_SUCCESS, which xe sets for an error
  constexpr uint32_t kFaultResponse = 1u << 10;
  uint32_t reply[] = {kActionPageFaultReply, kValid | kUnserviced | kFaultResponse | (asid << 12),
                      (prefetch << 6) | (engineInstance << 7) | (engineClass << 13) | (data << 16)};
  (void)post(reply, "answer a page fault");
}

// The GuC's notices about contexts (xe_guc_sched_done_handler, xe_guc_deregister_done_handler,
// xe_guc_exec_queue_reset_handler, xe_guc_exec_queue_reset_failure_handler and
// xe_guc_exec_queue_memory_cat_error_handler).
bool Submission::handleMessage(std::span<const uint32_t> message) {
  auto action = guc::hxgAction(message[0]);
  auto data = message.subspan(1);
  auto queue = [&](const char *notice) -> Queue * {
    if (data.empty()) {
      base::logError("%s: the GuC sent %s without a context.", gt_.name(), notice);
      return nullptr;
    }
    auto found = queues_.find(static_cast<uint16_t>(data[0]));
    if ((data[0] > 0xffff) || (found == queues_.end())) {
      base::logError("%s: the GuC sent %s for context %u, which the driver does not have.",
                     gt_.name(), notice, data[0]);
      return nullptr;
    }
    return found->second;
  };
  switch (action) {
  case kNoticeSchedContextModeDone:
    if (auto *q = queue("a scheduling change")) {
      if ((data.size() >= 2) && data[1]) {
        q->pendingEnable_ = false;
      } else {
        q->pendingDisable_ = false;
      }
    }
    break;
  case kNoticeDeregisterContextDone:
    if (auto *q = queue("a deregistration")) {
      q->deregistered_ = true;
    }
    break;
  case kNoticeContextReset:
    if (auto *q = queue("a context reset")) {
      base::logError("%s: the GuC reset %s's context %u%s%s (job %u started, %u finished).",
                     gt_.name(), q->engine_.name, q->gucId_, q->owner_.empty() ? "" : " of ",
                     q->owner_.c_str(), q->seqnos_->read32(lrc::kStartSeqno), q->completed());
      auto captured = guc_.takeCapture(q->gucId_);
      if (captured.empty()) {
        base::logInfo("%s: the GuC captured nothing of context %u.", gt_.name(), q->gucId_);
      }
      for (const auto &line : captured) {
        base::logInfo("%s: %s", gt_.name(), line.c_str());
      }
      // A context lost already, to a memory fault or the watchdog, is not counted again.
      bool hung = !q->lost_;
      q->lost_ = true;
      if (hung && !q->kernel_ && onHang) {
        onHang(q->owner_);
      }
    }
    break;
  case kNoticeMemoryCatError:
    if (auto *q = queue("a memory fault")) {
      base::logError("%s: %s's context %u touched memory it may not (type %x).", gt_.name(),
                     q->engine_.name, q->gucId_, data.size() >= 2 ? data[1] : 0);
      q->lost_ = true;
    }
    break;
  case kNoticePageFault:
    pageFault(data);
    return true;
  case kNoticeEngineFailure: {
    // xe_guc_exec_queue_reset_failure_handler, which resets the GT.
    auto gucClass = data.size() > 0 ? data[0] : 0;
    auto instance = data.size() > 1 ? data[1] : 0;
    const char *name = "an unknown engine";
    for (const auto &engine : setup_.engines) {
      if ((engine.gucClass == gucClass) && (engine.instance == instance)) {
        name = engine.name;
      }
    }
    needReset(std::string("the GuC could not reset ") + name + " (reason " +
              std::to_string(data.size() > 2 ? data[2] : 0) + ")");
    break;
  }
  default:
    return false;
  }
  account();
  changed_.notify();
  return true;
}
} // namespace desktop::intel_gpu
