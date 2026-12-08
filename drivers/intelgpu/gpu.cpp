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
#include "native.h"

#include <drm-uapi/xe_drm.h>

#include <algorithm>
#include <base/clock.h>
#include <base/commandline.h>
#include <base/log.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>

namespace desktop::intel_gpu {
namespace {
// The GuC firmware for Panther Lake, which Wildcat Lake's GTs run, under the name linux-firmware
// gives it. Both GTs load the one image.
constexpr const char *kGucPath = "/Desktop/Firmware/xe/ptl_guc_70.bin";
constexpr const char *kHucPath = "/Desktop/Firmware/xe/ptl_huc.bin";

// The IP versions this driver knows, as GMD_ID gives them: Xe3 LPG 30.03 and Xe3 LPM 30.02.
constexpr unsigned kGraphicsVersion = 3003;
constexpr unsigned kMediaVersion = 3002;

// How many unexpected engine interrupts are logged.
constexpr unsigned kLoggedEngineInterrupts = 16;

// How many times within kHangWindow one program's work may hang, whether the GuC reset its context
// or the driver took it off its engine, before the driver stops serving it, so a client that hangs
// the GPU again at once cannot keep it busy recovering; and how many GT resets the GPU may need in
// it before the driver stops serving every client. The AMD driver's limits.
constexpr size_t kHangLimit = 3;
constexpr size_t kResetLimit = 8;
constexpr auto kHangWindow = std::chrono::seconds(60);
// How long GDRST's full reset may take (do_gt_reset).
constexpr auto kGtResetTimeout = std::chrono::milliseconds(5);
// The command-line option that keeps clients from compressing.
constexpr const char *kCompressionOption = "intelgpu.compression";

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

// How long a GT's sleep counter takes to wrap.
constexpr auto kResidencyWrap = std::chrono::nanoseconds(uint64_t{gt::kResidencyNanoseconds} << 32);

// What a GT's frequency is limited by now (the bits of GT0_PERF_LIMIT_REASONS_MASK, which
// xe_gt_throttle names), in the words stats::limitNames has for the processor's, or "nothing".
std::string limits(uint32_t reasons) {
  static constexpr std::pair<uint32_t, const char *> kReasons[] = {
      {1u << 0, "hot signal"},          {1u << 1, "temperature"},
      {1u << 5, "average temperature"}, {1u << 6, "regulator temperature"},
      {1u << 7, "regulator current"},   {1u << 8, "peak power"},
      {1u << 10, "sustained power"},    {1u << 11, "burst power"}};
  std::string text;
  for (auto [bit, name] : kReasons) {
    if (reasons & bit) {
      text += std::string(text.empty() ? "" : ", ") + name;
    }
  }
  return text.empty() ? "nothing" : text;
}

// Whether a GT is running, from its C-state (gt::coreState).
bool running(unsigned state) {
  return (state != gt::kCoreStateC6) && (state != gt::kCoreStateReset);
}
} // namespace

Gpu::Gpu(base::Executor &executor, const Mmio &mmio, Presenting &display, base::Device access,
         base::Pageset configPages, base::Vmar configMapping, volatile uint8_t *configuration,
         uint16_t deviceId, uint8_t revision)
    : executor_(executor), mmio_(mmio), display_(display), access_(std::move(access)),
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
  interrupts_.onDisplay = [this] { display_.displayInterrupt(); };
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
  readHucFirmware();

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
  } else {
    // The display's too, whatever becomes of the GTs, so its flips need not be polled for.
    (void)display_.takeInterrupts();
  }

  primaryGuc_ = std::make_unique<Guc>(executor_, primary_, memory_, *firmware_, *image_, deviceId_,
                                      revision_);
  mediaGuc_ =
      std::make_unique<Guc>(executor_, media_, memory_, *firmware_, *image_, deviceId_, revision_);
  if (!primaryGuc_->allocate() || !mediaGuc_->allocate()) {
    co_return false;
  }
  if (hucFirmware_) {
    huc_ = Huc::create(media_, memory_, std::move(*hucFirmware_));
    hucFirmware_.reset();
  }
  // xe brings up the primary GT completely, then the media GT.
  if (!(co_await loadMinimal(primary_, *primaryGuc_)) ||
      !(co_await loadFull(primary_, *primaryGuc_)) || !(co_await loadMinimal(media_, *mediaGuc_)) ||
      !(co_await loadFull(media_, *mediaGuc_))) {
    co_return false;
  }
  base::logInfo("GPU: both GTs are set up and their GuCs manage their power (%llu interrupts).",
                static_cast<unsigned long long>(interrupts_.interrupts()));
  if (!(co_await checkVm())) {
    co_return false;
  }
  (void)co_await startCompression();
  // The GPU service, served to clients once the gate the device holds opens on it.
  service_.reset(new gpuservice::Device{executor_});
  backend_ = std::make_unique<XeBackend>(*this, *service_);
  char name[64];
  snprintf(name, sizeof(name), "Intel Xe3 graphics (%04x)", deviceId_);
  server_ = std::make_unique<gpuservice::Server>(*service_, *backend_, name);
  if (!(co_await checkNative())) {
    server_.reset();
    co_return false;
  }
  for (unsigned index = 0; index < 2; ++index) {
    slept_[index] = {primary_.read(index ? gt::kMediaMc6Residency : gt::kRc6Residency),
                     base::MonotonicClock::now()};
  }
  server_->onPowerSample(
      [this](::Gpu::PowerSampleResults::Builder results) { powerSample(results); });
  server_->onPowerReport([this] { return powerReport(); });
  for (unsigned index = 0; index < 2; ++index) {
    submissions_[index]->onHang = [this](const std::string &application) { hung(application); };
    submissions_[index]->onResetNeeded = [this, index](std::string why) {
      requestReset(index, std::move(why));
    };
    gucs()[index]->onFailure = [this, index](const char *what) { requestReset(index, what); };
  }
  base::logInfo("GPU: serving the xe native context; each client's context may hold %llu MB of "
                "system memory.",
                static_cast<unsigned long long>(backend_->memoryLimit() >> 20));
  co_return true;
}

Gpu::~Gpu() = default;

// Compression, unless intelgpu.compression=0 turns it off: where firmware set memory aside for
// flat CCS (probe_has_flat_ccs), a queue on bcs0 to clear buffers' metadata, which it first does
// for a buffer of the driver's, checking its contents stay as they were. False after logging, with
// nothing compressed.
base::Async<bool> Gpu::startCompression() {
  if (base::commandLineOption(kCompressionOption) == "0") {
    base::logInfo("GPU: intelgpu.compression=0 keeps clients from compressing.");
    co_return false;
  }
  if (!primary_.wake(Gt::kDomainGt)) {
    co_return false;
  }
  auto steering = gt::steering(facts_[0], gt::kFlatCcsBaseLower);
  auto flatCcs = primary_.unicastRead(gt::kFlatCcsBaseLower, steering.group, steering.instance);
  primary_.release(Gt::kDomainGt);
  if (!(flatCcs & gt::kFlatCcsEnable)) {
    base::logWarning("GPU: firmware set no memory aside for flat CCS (%08x), so nothing is "
                     "compressed.",
                     flatCcs);
    co_return false;
  }
  const auto *bcs0 = setups_[0].find(gt::kClassCopy, 0);
  if (!bcs0) {
    base::logWarning("GPU: no bcs0 to clear flat CCS with, so nothing is compressed.");
    co_return false;
  }
  auto ccs = FlatCcs::create(executor_, memory_, *submissions_[0], gucs(), nextAsid_++, *bcs0);
  constexpr size_t kCheckSize = 64 << 10;
  auto check = memory_.allocatePages(kCheckSize, "flat CCS check");
  if (!ccs || !check) {
    co_return false;
  }
  // A pattern in memory, where the processor's caches cannot hide what the copy engine wrote.
  std::memset(check->bytes(), 0xa5, check->size());
  writeBack(check->bytes(), check->size());
  bool cleared = false;
  auto start = base::MonotonicClock::now();
  if (!(co_await ccs->clear(*check, cleared))) {
    // A clear that did not finish may still be reading the queue's batch and writing the check
    // buffer's metadata.
    (void)ccs.release();
    (void)check.release();
    co_return false;
  }
  auto took =
      std::chrono::duration_cast<std::chrono::microseconds>(base::MonotonicClock::now() - start);
  writeBack(check->bytes(), check->size());
  const auto *bytes = check->bytes();
  for (size_t at = 0; at < check->size(); ++at) {
    if (bytes[at] != 0xa5) {
      base::logError("GPU: clearing flat CCS changed the memory it describes (byte %zu is %02x), "
                     "so nothing is compressed.",
                     at, bytes[at]);
      co_return false;
    }
  }
  base::logInfo("GPU: flat CCS is set up; clients may compress. Clearing a %zu KB buffer's took "
                "%lld us.",
                kCheckSize >> 10, static_cast<long long>(took.count()));
  ccs_ = std::move(ccs);
  co_return true;
}

namespace {
base::Async<bool> pause(base::Executor &executor, std::chrono::microseconds duration) {
  auto timer = base::Timer::create();
  timer.setAfter(duration);
  (void)co_await base::Awaitable(executor, timer.handle());
  co_return true;
}

// Maps a pageset the driver gave out into the driver, to read and write what a client would.
struct Mapped {
  base::Vmar vmar;
  uint8_t *bytes = nullptr;

  bool map(const base::Pageset *pages, size_t size, MemoryCache cache = MemoryCache::kWriteBack) {
    if (!pages) {
      return false;
    }
    try {
      vmar = base::Vmar::reserve(kCurrentAddressSpace, size);
      bytes = reinterpret_cast<uint8_t *>(
          vmar.map(*pages, size, MemoryPermissions::kReadWrite, cache, 0, vmar.start()));
    } catch (const std::exception &) {
      return false;
    }
    return true;
  }
};
} // namespace

// What a client of the xe native context does, done by the driver through the backend before any
// client can: the engines queried, a VM, two buffers made and bound, a queue on rcs0 and one on
// vcs0, each running a batch that stores a value through the VM, and the values read back, then
// all of it taken down. Its commands are framed and answered as a client's are.
base::Async<bool> Gpu::checkNative() {
  constexpr size_t kResponses = 16384;
  constexpr uint64_t kTarget = 0x0000'0001'0000'0000;
  constexpr uint64_t kBatch = 0x0000'0002'0000'0000;
  const char *reason = nullptr;
  auto created = backend_->createContext({}, reason);
  if (!created) {
    base::logError("GPU: no xe native context for the check: %s.", reason ? reason : "unknown");
    co_return false;
  }
  auto &context = static_cast<XeContext &>(*created);
  const auto *responsePages = context.createResponses(kResponses);
  Mapped responses;
  if (!responses.map(responsePages, kResponses)) {
    co_return false;
  }
  auto *answers = responses.bytes + sizeof(desktop_xe_shared);
  uint32_t seqno = 0;
  bool passed = true;
  const char *failed = nullptr;

  // Sends one command, its answer of `answerSize` bytes to the response memory's start.
  auto send = [&](std::vector<uint8_t> command, size_t answerSize,
                  uint32_t timeline) -> base::Async<std::optional<uint32_t>> {
    auto *header = reinterpret_cast<desktop_xe_request *>(command.data());
    header->len = static_cast<uint32_t>(command.size());
    header->seqno = ++seqno;
    header->rsp_off = 0;
    std::memset(answers, 0, answerSize);
    uint32_t length = static_cast<uint32_t>(answerSize);
    std::memcpy(answers, &length, sizeof(length));
    co_return co_await context.execute(command, timeline);
  };
  auto request = [](uint32_t cmd, size_t size) {
    std::vector<uint8_t> bytes(size);
    reinterpret_cast<desktop_xe_request *>(bytes.data())->cmd = cmd;
    return bytes;
  };
  auto result = [&] { return reinterpret_cast<desktop_xe_result *>(answers)->ret; };

  // The engines a client sees.
  auto query = request(DESKTOP_XE_DEVICE_QUERY, sizeof(desktop_xe_device_query));
  reinterpret_cast<desktop_xe_device_query *>(query.data())->query = DRM_XE_DEVICE_QUERY_ENGINES;
  reinterpret_cast<desktop_xe_device_query *>(query.data())->size = 4096;
  auto engines =
      (co_await send(query, sizeof(desktop_xe_device_query_response) + 4096, 0)) && !result()
          ? reinterpret_cast<desktop_xe_device_query_response *>(answers)->total_size
          : 0;

  // A VM, and a buffer for the values and one for the batches, bound in it.
  auto vmCreate = request(DESKTOP_XE_VM_CREATE, sizeof(desktop_xe_vm_create));
  reinterpret_cast<desktop_xe_vm_create *>(vmCreate.data())->flags =
      DRM_XE_VM_CREATE_FLAG_SCRATCH_PAGE;
  uint32_t vm = 0;
  if ((co_await send(vmCreate, sizeof(desktop_xe_vm_create_response), 0)) && !result()) {
    vm = reinterpret_cast<desktop_xe_vm_create_response *>(answers)->vm_id;
  }
  std::array<gpuservice::BackendObject *, 2> objects{};
  for (uint32_t blob = 1; blob <= 2; ++blob) {
    auto gem = request(DESKTOP_XE_GEM_CREATE, sizeof(desktop_xe_gem_create));
    auto &create = *reinterpret_cast<desktop_xe_gem_create *>(gem.data());
    create.size = 4096;
    create.placement = 1;
    create.blob_id = blob;
    create.cpu_caching = DRM_XE_GEM_CPU_CACHING_WB;
    if ((co_await send(gem, sizeof(desktop_xe_gem_create_response), 0)) && !result()) {
      objects[blob - 1] = context.claim(blob, 4096);
    }
  }
  if (!engines || !vm || !objects[0] || !objects[1]) {
    failed = "a query, VM or buffer";
  }

  Mapped target;
  Mapped batches;
  MemoryCache cache{};
  if (!failed && (!target.map(context.view(*objects[0], cache), 4096, cache) ||
                  !batches.map(context.view(*objects[1], cache), 4096, cache))) {
    failed = "mapping the buffers";
  }
  if (!failed) {
    // Two batches, each storing its own value at its own place.
    for (uint32_t index = 0; index < 2; ++index) {
      std::vector<uint32_t> batch;
      lrc::storeThroughVm(batch, kTarget + index * 8, 0x5e570000 | index);
      batch.push_back(lrc::kBatchBufferEnd);
      std::memcpy(batches.bytes + index * 64, batch.data(), batch.size() * 4);
    }
    auto bind =
        request(DESKTOP_XE_VM_BIND, sizeof(desktop_xe_vm_bind) + 2 * sizeof(desktop_xe_bind_op));
    auto &binding = *reinterpret_cast<desktop_xe_vm_bind *>(bind.data());
    binding.vm_id = vm;
    binding.num_binds = 2;
    binding.ops[0] = {.res_id = objects[0]->resourceId,
                      .pat_index = 1,
                      .range = 4096,
                      .addr = kTarget,
                      .op = DRM_XE_VM_BIND_OP_MAP};
    binding.ops[1] = {.res_id = objects[1]->resourceId,
                      .pat_index = 1,
                      .range = 4096,
                      .addr = kBatch,
                      .op = DRM_XE_VM_BIND_OP_MAP};
    if (!(co_await send(bind, sizeof(desktop_xe_result), 0)) || result()) {
      failed = "binding the buffers";
    }
  }

  // A queue on rcs0 and one on vcs0, each running its batch.
  std::array<std::pair<uint32_t, uint32_t>, 2> queues{};
  constexpr desktop_xe_engine kEngines[] = {
      {.engine_class = DRM_XE_ENGINE_CLASS_RENDER, .engine_instance = 0, .gt_id = 0},
      {.engine_class = DRM_XE_ENGINE_CLASS_VIDEO_DECODE, .engine_instance = 0, .gt_id = 1}};
  for (uint32_t index = 0; (index < 2) && !failed; ++index) {
    auto create = request(DESKTOP_XE_EXEC_QUEUE_CREATE,
                          sizeof(desktop_xe_exec_queue_create) + sizeof(desktop_xe_engine));
    auto &queue = *reinterpret_cast<desktop_xe_exec_queue_create *>(create.data());
    queue.vm_id = vm;
    queue.width = 1;
    queue.num_placements = 1;
    queue.priority = 1;
    queue.instances[0] = kEngines[index];
    if (!(co_await send(create, sizeof(desktop_xe_exec_queue_create_response), 0)) || result()) {
      failed = "creating a queue";
      break;
    }
    auto created = *reinterpret_cast<desktop_xe_exec_queue_create_response *>(answers);
    queues[index] = {created.exec_queue_id, created.timeline};
    auto run = request(DESKTOP_XE_EXEC, sizeof(desktop_xe_exec));
    auto &exec = *reinterpret_cast<desktop_xe_exec *>(run.data());
    exec.exec_queue_id = created.exec_queue_id;
    exec.num_batch_buffer = 1;
    exec.address = kBatch + index * 64;
    auto sequence = co_await send(run, 0, created.timeline);
    if (!sequence) {
      failed = "submitting a batch";
      break;
    }
    // Its completion on the progress page, as a client waits for it.
    for (unsigned wait = 0; wait < 1000; ++wait) {
      context.retire();
      if (static_cast<int32_t>(context.progress().page().completed[created.timeline] - *sequence) >=
          0) {
        break;
      }
      (void)co_await pause(executor_, std::chrono::milliseconds(1));
    }
    uint32_t found = 0;
    std::memcpy(&found, target.bytes + index * 8, sizeof(found));
    if (found != (0x5e570000 | index)) {
      base::logError("GPU: the xe native context's batch on %s stored %08x, not %08x (timeline "
                     "%u at %u of %u).",
                     index ? "vcs0" : "rcs0", found, 0x5e570000 | index, created.timeline,
                     context.progress().page().completed[created.timeline], *sequence);
      passed = false;
    }
  }

  // Taken down as a client would: queues, then the mappings, then everything with the context.
  for (auto [queue, timeline] : queues) {
    if (queue) {
      auto destroy = request(DESKTOP_XE_EXEC_QUEUE_DESTROY, sizeof(desktop_xe_exec_queue_destroy));
      reinterpret_cast<desktop_xe_exec_queue_destroy *>(destroy.data())->exec_queue_id = queue;
      (void)co_await send(destroy, sizeof(desktop_xe_result), 0);
    }
  }
  target = {};
  batches = {};
  responses = {};
  (void)co_await context.close();
  if (failed) {
    base::logError("GPU: the xe native context failed its check at %s.", failed);
    co_return false;
  }
  if (passed) {
    base::logInfo("GPU: an xe native context ran batches on rcs0 and vcs0 through VM %u, as a "
                  "client would (%u bytes of engines).",
                  vm, engines);
  }
  co_return passed;
}

uint32_t Gpu::submissionVersion() const {
  auto version = firmware_->submissionVersion;
  return (guc::versionMajor(version) << 16) | (guc::versionMinor(version) << 8) |
         guc::versionPatch(version);
}

// Its upper half before and after the lower, read again if the lower wrapped between.
std::optional<uint64_t> Gpu::timestamp(unsigned gt, const gt::Engine &engine) {
  auto &which = gt ? media_ : primary_;
  auto domains = Gt::kDomainGt | engine.domain;
  if (!which.wake(domains)) {
    return std::nullopt;
  }
  uint32_t upper = 0;
  uint32_t lower = 0;
  for (unsigned attempt = 0; attempt < 3; ++attempt) {
    upper = which.read(gt::ringTimestampUpper(engine.base));
    lower = which.read(gt::ringTimestamp(engine.base));
    if (which.read(gt::ringTimestampUpper(engine.base)) == upper) {
      break;
    }
  }
  which.release(domains);
  return (uint64_t{upper} << 32) | lower;
}

// One VM with scratch pages, as Mesa makes them, used by every engine of both GTs: each writes
// through its page tables to a buffer mapped high in the 48-bit space, to a range mapped to
// nothing and to an unmapped one (both of which drop the write rather than fault), and the buffer
// is read back. The buffer is then unmapped, which invalidates both GTs' translations, and mapped
// elsewhere, and a write to its old address must not reach it. Last, a 2 MiB buffer is mapped as
// one 2 MiB page and written at both ends, then a page is unmapped from its middle, which splits
// it into hinted 4 KiB entries: a write there must be dropped and its neighbors' must land.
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
  ++index;

  constexpr uint64_t kLarge = 0x0000'0020'0000'0000;
  constexpr size_t kLargeSize = 2 << 20;
  constexpr size_t kMiddle = kLargeSize / 2;
  auto large = memory_.allocateContiguous(kLargeSize, "VM check", false);
  if (!large) {
    co_return false;
  }
  const char *pages = "";
  if (large->deviceAddress(0) % kLargeSize) {
    pages = " (its 2 MiB buffer was not 2 MiB-aligned, so 2 MiB pages went unchecked)";
  } else {
    if (!vm->map(kLarge, *large, 0, kLargeSize, kCachedCoherent, false)) {
      co_return false;
    }
    batch.clear();
    lrc::storeThroughVm(batch, kLarge, 0x1a560000);
    lrc::storeThroughVm(batch, kLarge + kLargeSize - 4, 0x1a560001);
    batch.push_back(lrc::kBatchBufferEnd);
    ran = co_await submissions_[0]->runInVm(*vm, rcs0, batch, kBatches + index++ * 0x10000);
    if (!ran || (large->read32(0) != 0x1a560000) || (large->read32(kLargeSize - 4) != 0x1a560001)) {
      base::logError("GPU: VM %u's 2 MiB page took %08x and %08x at its ends.", vm->asid(),
                     large->read32(0), large->read32(kLargeSize - 4));
      co_return false;
    }
    if (!(co_await vm->unmap(kLarge + kMiddle, ppgtt::kPage))) {
      co_return false;
    }
    batch.clear();
    lrc::storeThroughVm(batch, kLarge + kMiddle, 0x1a560002);
    lrc::storeThroughVm(batch, kLarge + kMiddle + ppgtt::kPage, 0x1a560003);
    lrc::storeThroughVm(batch, kLarge + kMiddle - ppgtt::kPage, 0x1a560004);
    batch.push_back(lrc::kBatchBufferEnd);
    ran = co_await submissions_[0]->runInVm(*vm, rcs0, batch, kBatches + index * 0x10000);
    if (!ran || large->read32(kMiddle) || (large->read32(kMiddle + ppgtt::kPage) != 0x1a560003) ||
        (large->read32(kMiddle - ppgtt::kPage) != 0x1a560004)) {
      base::logError("GPU: after a page was unmapped from VM %u's 2 MiB page, it took %08x, and "
                     "its neighbors %08x and %08x.",
                     vm->asid(), large->read32(kMiddle), large->read32(kMiddle + ppgtt::kPage),
                     large->read32(kMiddle - ppgtt::kPage));
      co_return false;
    }
    if (!(co_await vm->unmap(kLarge, kLargeSize))) {
      co_return false;
    }
    pages = ", and split a 2 MiB page";
  }
  base::logInfo("GPU: VM %u's page tables took writes from %s, dropped those to nothing, "
                "followed its buffer's move%s.",
                vm->asid(), report.c_str(), pages);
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

// xe_gt_init's part with every domain awake, then xe_uc_load_hw: the GT set up, on the media GT the
// HuC uploaded, the GuC's full load, its communication, the default contexts recorded, its
// configuration, SLPC and RC6, and the HuC authenticated. The domains are let go afterwards, so the
// GT can sleep, and a batch is run on each engine to check submission works without them. A HuC
// that cannot be uploaded or authenticated leaves the GT working without it, as xe goes on.
base::Async<bool> Gpu::loadFull(Gt &gt, Guc &guc) {
  if (!gt.wake(Gt::kDomainGt)) {
    co_return false;
  }
  bool done = readFacts(gt) && setUp(gt) && (co_await loadGuc(gt, guc));
  gt.release(Gt::kDomainGt);
  if (done) {
    done = co_await submissions_[gt.media() ? 1 : 0]->checkEngines();
  }
  co_return done;
}

// xe_uc_load_hw with every domain awake, the GT set up: the GuC's full load, with the HuC uploaded
// on the media GT, its communication, the default contexts recorded the first time and given to it
// again after a reset, its configuration, SLPC and RC6, and the HuC authenticated.
base::Async<bool> Gpu::loadGuc(Gt &gt, Guc &guc) {
  auto index = gt.media() ? 1 : 0;
  auto domains = allDomains(setups_[index]);
  if (!gt.wake(domains)) {
    co_return false;
  }
  auto *huc = gt.media() ? huc_.get() : nullptr;
  bool hucUploaded = false;
  bool done = (co_await guc.loadFull(facts_[index], setups_[index], huc, hucUploaded)) &&
              (co_await guc.enableCommunication());
  if (done && !submissions_[index]) {
    submissions_[index] = std::make_unique<Submission>(executor_, gt, guc, memory_, setups_[index]);
    done = co_await submissions_[index]->recordDefaultContexts();
  } else if (done) {
    done = submissions_[index]->restart();
  }
  done = done && (co_await guc.configure()) && (co_await guc.startPowerManagement());
  if (done && hucUploaded && !(co_await huc->authenticate(guc))) {
    base::logWarning("GPU: going on without the HuC.");
  }
  gt.release(domains);
  co_return done;
}

void Gpu::hung(const std::string &application) {
  auto now = base::MonotonicClock::now();
  std::erase_if(hangs_, [now](const Hang &past) { return now - past.at > kHangWindow; });
  hangs_.push_back({now, application, false});
  auto hangs = static_cast<size_t>(
      std::count_if(hangs_.begin(), hangs_.end(),
                    [&application](const Hang &past) { return past.application == application; }));
  if (!application.empty() && server_ && (hangs == kHangLimit + 1)) {
    server_->bar(application, "its work hung more than three times in a minute");
  }
}

void Gpu::requestReset(unsigned index, std::string why) {
  if (resetting_[index] || !server_ || !service_ || service_->failed) {
    return;
  }
  resetting_[index] = true;
  executor_.spawn(recover(index, std::move(why)));
}

// xe_gt_reset: the GT's clients held, its queues stopped, those with unfinished jobs lost, the GT
// reset and brought back, and the clients let go, whose lost queues lose their contexts. The
// display goes on, since a GT reset leaves it alone. Not serving any more where the GT did not come
// back, or after more than kResetLimit GT resets in kHangWindow.
base::Task Gpu::recover(unsigned index, std::string why) {
  auto &gt = index ? media_ : primary_;
  auto started = base::MonotonicClock::now();
  std::erase_if(hangs_, [started](const Hang &past) { return started - past.at > kHangWindow; });
  hangs_.push_back({started, std::string(), true});
  auto resets = static_cast<size_t>(
      std::count_if(hangs_.begin(), hangs_.end(), [](const Hang &past) { return past.reset; }));
  ++resetCount_;
  base::logError("%s: resetting the GT (GT reset %llu since boot): %s.", gt.name(),
                 static_cast<unsigned long long>(resetCount_), why.c_str());
  gucs()[index]->dumpLog(why.c_str());
  base::logSync();
  if (!holding_++) {
    server_->hold();
  }
  auto lost = submissions_[index]->stop();
  auto done = co_await resetGt(index);
  auto took =
      std::chrono::duration_cast<std::chrono::milliseconds>(base::MonotonicClock::now() - started)
          .count();
  resetting_[index] = false;
  if (done) {
    base::logWarning("%s: reset the GT in %lld ms; %zu queues with unfinished jobs were lost.",
                     gt.name(), static_cast<long long>(took), lost);
  } else {
    stopServing("its GT did not come back after a reset");
  }
  if (resets > kResetLimit) {
    stopServing("it needed more than eight GT resets in a minute");
  }
  backend_->retire(*server_);
  server_->retired();
  if (!--holding_ && !service_->failed) {
    server_->release();
  }
}

// xe_gt_reset's hardware part with every domain awake: GDRST's full reset (do_gt_reset), then
// do_gt_restart: the PAT, the GT set up again, the GuC loaded as at start and given the default
// contexts again. Then a batch on each engine, as at start. False after logging.
base::Async<bool> Gpu::resetGt(unsigned index) {
  auto &gt = index ? media_ : primary_;
  auto &guc = *gucs()[index];
  auto domains = allDomains(setups_[index]);
  if (!gt.wake(domains)) {
    co_return false;
  }
  gt.write(gt::kGdrst, gt::kGdrstFull);
  uint32_t gdrst = 0;
  bool done = co_await gt.poll(gt::kGdrst, gt::kGdrstFull, 0, kGtResetTimeout,
                               std::chrono::milliseconds(1), &gdrst);
  guc.stop();
  if (!done) {
    base::logError("%s: the GT did not reset (GDRST %08x).", gt.name(), gdrst);
  } else {
    gt.programPat();
    done = setUp(gt) && (co_await loadGuc(gt, guc));
  }
  gt.release(domains);
  if (done) {
    done = co_await submissions_[index]->checkEngines();
  }
  co_return done;
}

void Gpu::stopServing(const char *why) {
  if (service_->failed) {
    return;
  }
  base::logError("GPU: not serving clients any more: %s.", why);
  server_->fail();
}

void Gpu::readHucFirmware() {
  std::ifstream file(kHucPath, std::ios::binary);
  if (!file) {
    base::logWarning("GPU: no HuC firmware at %s; video goes on without it.", kHucPath);
    return;
  }
  std::string why;
  hucFirmware_ = HucFirmware::parse({std::istreambuf_iterator<char>(file), {}}, why);
  if (!hucFirmware_) {
    base::logWarning("GPU: %s is not HuC firmware this driver loads (%s); video goes on without "
                     "it.",
                     kHucPath, why.c_str());
    return;
  }
  base::logInfo("GPU: HuC firmware %u.%u.%u, %u bytes of code, a %u-byte signature.",
                hucFirmware_->major, hucFirmware_->minor, hucFirmware_->patch,
                hucFirmware_->codeSize, hucFirmware_->signatureSize);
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
  // The GSC's firmware is not loaded: it serves protected content, which the driver does not offer
  // (README.md#the-huc).
  facts.gscFirmware = false;
  if (!gt.media()) {
    for (unsigned n = 0; n < 3; ++n) {
      facts.geometryDss[n] = gt.read(gt::geometryDssEnable(n));
      facts.computeDss[n] = gt.read(gt::computeDssEnable(n));
    }
    facts.fuse3 = gt.read(gt::kMirrorFuse3);
    facts.fuse4 = gt.read(gt::kFuse4);
    facts.l3BankEnable = gt.read(gt::kL3BankEnable);
    euMask_ = gt.read(gt::kEuEnable);
    referenceClock_ = gt::timestampHz(gt.read(gt::kRpmConfig0));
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
  auto &pages = statusPages_[index];
  for (size_t at = 0; at < setup.engines.size(); ++at) {
    const auto &engine = setup.engines[at];
    for (const auto &setting : engine.settings) {
      gt.apply(setting);
    }
    // Allocated the first time; a reset sets the GT up again with the same pages.
    if (pages.size() == at) {
      auto page = memory_.allocate(4096, "engine status page");
      if (!page) {
        done = false;
        break;
      }
      pages.push_back(std::move(page));
    }
    gt.write(gt::ringHwsPga(engine.base), pages[at]->ggtt());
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

// Each source to its GuC or its GT's submission; then, once clients are served, what the engines
// finished and the queues the GuC reset reach their contexts.
void Gpu::onInterrupt(const Interrupts::Source &source) {
  // The media GT's engines are the decode and enhancement ones.
  auto media = (source.engineClass == gt::kClassVideoDecode) ||
               (source.engineClass == gt::kClassVideoEnhance);
  if (source.engineClass == Interrupts::kClassOther) {
    if ((source.instance == Interrupts::kInstancePrimaryGuc) && primaryGuc_) {
      primaryGuc_->interrupt(source.bits);
    } else if ((source.instance == Interrupts::kInstanceMediaGuc) && mediaGuc_) {
      mediaGuc_->interrupt(source.bits);
    } else if (loggedEngineInterrupts_++ < kLoggedEngineInterrupts) {
      base::logInfo("GPU: an interrupt from class %u instance %u, bits %04x.", source.engineClass,
                    source.instance, source.bits);
    }
  } else if (submissions_[media ? 1 : 0]) {
    submissions_[media ? 1 : 0]->engineInterrupt(source.engineClass, source.instance, source.bits);
  } else if (loggedEngineInterrupts_++ < kLoggedEngineInterrupts) {
    base::logInfo("GPU: an interrupt from class %u instance %u, bits %04x.", source.engineClass,
                  source.instance, source.bits);
  }
  if (backend_ && server_) {
    backend_->retire(*server_);
    server_->retired();
  }
}

// Both registers answer while the GTs sleep, so reading them wakes neither.
std::vector<sensors::Reading> Gpu::sensorReadings() const {
  std::vector<sensors::Reading> readings;
  for (auto [name, reg] : {std::pair{"Graphics limited by", gt::kPerfLimitReasons},
                           std::pair{"Media limited by", gt::kMediaPerfLimitReasons}}) {
    readings.push_back({.name = name,
                        .kind = ::SensorKind::STATE,
                        .value = 0,
                        .text = limits(primary_.read(reg) & gt::kPerfLimitReasonsMask),
                        .high = {},
                        .critical = {}});
  }
  return readings;
}

// The primary GT's clock and whether it runs; no fabric clock or firmware's count of how busy it
// is, which the GuC does not give; and each engine's ring, the primary GT's first.
void Gpu::powerSample(::Gpu::PowerSampleResults::Builder results) {
  auto actual = primary_.read(gt::kActualFrequency);
  results.setGraphicsClock(gt::ratioMhz(gt::actualRatio(actual)));
  results.setFabricClock(0);
  results.setBusy(-1);
  results.setGraphicsOn(running(gt::coreState(actual)));

  std::vector<Submission::Ring> rings;
  for (auto &submission : submissions_) {
    if (submission) {
      auto more = submission->rings();
      rings.insert(rings.end(), more.begin(), more.end());
    }
  }
  auto list = results.initRings(static_cast<unsigned>(rings.size()));
  for (unsigned index = 0; index < list.size(); ++index) {
    rings[index].use->sample(list[index], rings[index].name, rings[index].pending);
  }
}

void Gpu::suspending() {
  if (!primaryGuc_) {
    return;
  }
  asleep_ = {primary_.read(gt::kRc6Residency), primary_.read(gt::kMediaMc6Residency)};
}

// In seconds rather than a share, since the monotonic clock does not count the time asleep; the
// Acpi service logs how long that was. The counters wrap every 5498 s (kResidencyWrap), so a longer
// sleep's figures are short.
void Gpu::resumed() {
  auto before = std::exchange(asleep_, std::nullopt);
  if (!before) {
    return;
  }
  auto seconds = [&](unsigned index, uint32_t now) {
    return static_cast<double>(now - (*before)[index]) * gt::kResidencyNanoseconds / 1e9;
  };
  base::logInfo("GPU: while suspended to idle, the graphics GT slept in RC6 for %.1f s and the "
                "media GT in MC6 for %.1f s, counted modulo 5498 s.",
                seconds(0, primary_.read(gt::kRc6Residency)),
                seconds(1, primary_.read(gt::kMediaMc6Residency)));
}

// A line for each GT: its C-state and clock, its fused range, how much of the time since the last
// report it slept and what limits its frequency; then each engine's ring that holds work, and how
// many contexts clients hold.
std::string Gpu::powerReport() {
  std::string report;
  auto now = base::MonotonicClock::now();
  for (unsigned index = 0; index < 2; ++index) {
    auto &gt = index ? media_ : primary_;
    auto *guc = index ? mediaGuc_.get() : primaryGuc_.get();
    // The sleep counters and limit reasons are outside the media GT's window, so both are read
    // through the primary GT's.
    auto counter = primary_.read(index ? gt::kMediaMc6Residency : gt::kRc6Residency);
    auto reasons = primary_.read(index ? gt::kMediaPerfLimitReasons : gt::kPerfLimitReasons);
    auto actual = gt.read(gt::kActualFrequency);
    auto state = gt::coreState(actual);

    auto elapsed = now - slept_[index].at;
    char slept[96];
    if (elapsed >= kResidencyWrap) {
      snprintf(slept, sizeof(slept), "%s unknown, its counter having wrapped since the last report",
               index ? "MC6" : "RC6");
    } else {
      auto asleep =
          static_cast<double>(counter - slept_[index].counter) * gt::kResidencyNanoseconds;
      auto total = static_cast<double>(
          std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
      snprintf(slept, sizeof(slept), "%s %.0f%% of the %.1f s since the last report",
               index ? "MC6" : "RC6", total > 0 ? std::min(100.0, asleep * 100 / total) : 0.0,
               total / 1e9);
    }
    slept_[index] = {counter, now};

    char line[256];
    snprintf(line, sizeof(line), "%s (%s): %s, %u MHz of %u-%u; %s; limited by %s\n", gt.name(),
             index ? "media" : "graphics", running(state) ? "running" : "asleep",
             gt::ratioMhz(gt::actualRatio(actual)), guc ? gt::ratioMhz(guc->rpn()) : 0,
             guc ? gt::ratioMhz(guc->rp0()) : 0, slept,
             limits(reasons & gt::kPerfLimitReasonsMask).c_str());
    report += line;
  }

  std::string rings;
  for (auto &submission : submissions_) {
    if (!submission) {
      continue;
    }
    for (const auto &ring : submission->rings()) {
      if (ring.pending) {
        rings += std::string(rings.empty() ? "" : ", ") + ring.name + " (" +
                 std::to_string(ring.pending) + " pending)";
      }
    }
  }
  report += "Rings: " + (rings.empty() ? std::string("all empty") : rings) + "\n";
  report += "Contexts: " + std::to_string(server_ ? server_->contextCount() : 0) + "\n";
  return report;
}
} // namespace desktop::intel_gpu
