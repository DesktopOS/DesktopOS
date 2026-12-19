/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The xe native context
 *   Desktop Drivers
 **********************************************************/
#include "native.h"

#include "gpu.h"
#include "ppgtt.h"

#include <algorithm>
#include <base/log.h>
#include <base/system/system.h>
#include <bit>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <gpu/native.h>
#include <vector>
// clang-format off
#include <virtio/virtio-gpu/drm_hw.h>
// clang-format on
#include <drm-uapi/drm_fourcc.h>
#include <drm-uapi/xe_drm.h>

namespace desktop::intel_gpu {
namespace {
using namespace std::chrono_literals;

// What a context may hold of system memory where the machine's size is unknown.
constexpr uint64_t kFallbackLimit = uint64_t{2} << 30;

// How long a queue's jobs may take to finish as it is destroyed or its context closes.
constexpr auto kDrainLimit = 5000ms;

// The system memory region, the only one an integrated GPU has.
constexpr uint32_t kSystemPlacement = 1u << 0;

template <typename T> const T &as(const uint8_t *command) {
  return *reinterpret_cast<const T *>(command);
}

// The exec queue priorities clients set, as DRM's scheduler numbers them (DRM_SCHED_PRIORITY_MIN,
// _NORMAL and _HIGH), and as the GuC schedules them (xe_exec_queue_prio_to_guc).
constexpr uint32_t kPriorityLow = 0;
constexpr uint32_t kPriorityNormal = 1;
constexpr uint32_t kPriorityHigh = 2;

// Where a presented linear surface starts in the GGTT: on a 256 KB boundary, as i915 aligns
// linear surfaces from display 9 (intel_linear_alignment).
constexpr uint32_t kScanoutAlignment = 256u << 10;

// Where a display page table starts in the GGTT: on a 2 MB boundary, 512 times the 4 KB a Tile4
// surface needs, as tgl_plane_min_alignment asks of PLANE_SURF's GGTT address of a DPT.
constexpr uint32_t kTableAlignment = 2u << 20;

// A Tile4 tile: 4 KB, 128 bytes wide and 32 rows high.
constexpr uint32_t kTileBytes = 0x1000;
constexpr uint32_t kTileWidth = 128;
constexpr uint32_t kTileRows = 32;

// The widest stride a plane takes from display 13 (adl_plane_max_stride).
constexpr uint64_t kMaxStride = 128u << 10;

uint32_t gucPriority(uint32_t priority) {
  switch (priority) {
  case kPriorityLow:
    return Submission::kPriorityNormal;
  case kPriorityHigh:
    return Submission::kPriorityHigh;
  default:
    return Submission::kPriorityKmdNormal;
  }
}

// Whether clients may submit to `engine`: xe keeps the last copy engine, BCS8, for page fault
// migration on a GPU that can take page faults, and does not offer it.
bool offered(const gt::Engine &engine) {
  return !((engine.engineClass == gt::kClassCopy) && (engine.instance == 8));
}

int64_t nanoseconds(const timespec &time) {
  return int64_t{time.tv_sec} * 1000000000 + time.tv_nsec;
}
} // namespace

// A display page table (DPT): what the plane reads a Tile4 surface through from display 13, a
// table of GGTT-style entries, one a tile, that PLANE_SURF names by its own GGTT address. From
// display 14 the plane steps from one row of tiles to the next by the stride rounded up to a power
// of two, at least 8 tiles, so each row's entries start that far apart and the gap between them
// stays empty, as Linux's remapped view lays them out (intel_fb_needs_pot_stride_remap). The table
// leaves the GGTT before its pages go.
struct DisplayTable {
  DisplayTable(const DisplayTable &) = delete;
  DisplayTable &operator=(const DisplayTable &) = delete;
  DisplayTable() = default;
  ~DisplayTable() {
    if (address) {
      ggtt->unmap(address, table->size());
      ggtt->release(address, table->size());
    }
  }

  bool maps(uint64_t start, uint32_t width, uint32_t height) const {
    return (first == start) && (columns == width) && (rows == height);
  }

  Ggtt *ggtt = nullptr;
  std::unique_ptr<Buffer> table;
  uint32_t address = 0;
  // What it maps: `rows` rows of `columns` tiles each, consecutive in the buffer from its `first`
  // byte.
  uint64_t first = 0;
  uint32_t columns = 0;
  uint32_t rows = 0;
};

namespace {
// A table mapping `rows` rows of `columns` tiles of `buffer` from its byte `first`, uncached as xe
// maps what the display reads, written back to memory, since the display does not snoop, and then
// placed in the GGTT. Null after logging.
std::shared_ptr<DisplayTable> mapTiles(Memory &memory, const Buffer &buffer, uint64_t first,
                                       uint32_t columns, uint32_t rows) {
  auto pitch = std::bit_ceil(std::max(columns, 8u));
  auto table = std::make_shared<DisplayTable>();
  table->table =
      memory.allocatePages(size_t{rows} * pitch * sizeof(uint64_t), "display page table");
  if (!table->table) {
    return nullptr;
  }
  auto *entries = table->table->at<uint64_t>(0);
  for (uint32_t row = 0; row < rows; ++row) {
    for (uint32_t column = 0; column < columns; ++column) {
      auto tile = first + (uint64_t{row} * columns + column) * kTileBytes;
      entries[size_t{row} * pitch + column] = Ggtt::entry(buffer.deviceAddress(tile), true);
    }
  }
  writeBack(entries, table->table->size());

  auto &ggtt = memory.ggtt();
  auto address = ggtt.reserve(table->table->size(), kTableAlignment);
  if (!address) {
    base::logWarning("GPU: no GGTT space for a display page table of %zu KB.",
                     table->table->size() >> 10);
    return nullptr;
  }
  std::vector<uint64_t> pages(table->table->size() / ppgtt::kPage);
  for (size_t page = 0; page < pages.size(); ++page) {
    pages[page] = table->table->deviceAddress(page * ppgtt::kPage);
  }
  ggtt.map(*address, pages, true);
  table->ggtt = &ggtt;
  table->address = *address;
  table->first = first;
  table->columns = columns;
  table->rows = rows;
  return table;
}
} // namespace

XeBackend::XeBackend(Gpu &gpu, gpuservice::Device &device)
    : gpu_(gpu), device_(device), memoryLimit_(kFallbackLimit) {
  SystemMemoryInfo memory{};
  if (base::systemMemoryInfo(&memory) == SystemCallError::kSuccess) {
    memoryLimit_ = memory.totalPages * memory.pageSize / 2;
  } else {
    base::logWarning("GPU: the machine's memory is unknown: each GPU context may hold %llu MB.",
                     static_cast<unsigned long long>(memoryLimit_ >> 20));
  }
}

// virgl_renderer_capset_drm with DesktopOS's context type, the integrated GPU's PCI identity
// (00:02.0) where Mesa's Intel virtio layer reads it, the protocol's version, and the PAT index
// clients compress through where the driver offers compression.
std::vector<uint8_t> XeBackend::capset() const {
  virgl_renderer_capset_drm capset{};
  capset.version_major = DESKTOP_XE_VERSION_MAJOR;
  capset.version_minor = DESKTOP_XE_VERSION_MINOR;
  capset.context_type = DESKTOP_XE_CONTEXT_TYPE;
  desktop_xe_capset xe{.pci_bus = 0,
                       .pci_dev = 2,
                       .pci_func = 0,
                       .pci_revision_id = gpu_.revision(),
                       .pci_domain = 0,
                       .pci_device_id = gpu_.deviceId(),
                       .version = (DESKTOP_XE_VERSION_MAJOR << 16) | DESKTOP_XE_VERSION_MINOR,
                       .max_queues = kPresentTimeline - 1,
                       .compressed_pat = gpu_.flatCcs() ? gt::kPatCompressedCoherent : 0};
  static_assert(sizeof(xe) <= sizeof(capset.u));
  std::memcpy(&capset.u, &xe, sizeof(xe));
  auto *bytes = reinterpret_cast<const uint8_t *>(&capset);
  return {bytes, bytes + sizeof(capset)};
}

uint64_t XeBackend::apertureSize(bool) const { return memoryLimit_; }

std::unique_ptr<gpuservice::BackendContext>
XeBackend::createContext(const gpuservice::Client &client, const char *&reason) {
  auto context = std::make_unique<XeContext>(*this, client);
  if (!context->start(reason)) {
    return nullptr;
  }
  return context;
}

// Tile4, which renders faster than linear, after compressed Tile4 where compression is offered.
std::vector<uint64_t> XeBackend::presentModifiers() const {
  if (gpu_.flatCcs()) {
    return {I915_FORMAT_MOD_4_TILED_LNL_CCS, I915_FORMAT_MOD_4_TILED};
  }
  return {I915_FORMAT_MOD_4_TILED};
}

// A buffer of the context's filling the panel. A linear one is mapped into the GGTT the first time
// it is presented and from then on until its memory goes; a Tile4 one, compressed or not, through a
// display page table made for its layout, which the memory keeps while it is presented the same
// way. The display holds both while it may read them. A compressed buffer's flat CCS is cleared
// first if no compressed mapping has cleared it, so what was written to it uncompressed shows as it
// is.
base::Async<gpuservice::Presented> XeBackend::present(gpuservice::BackendContext &context,
                                                      gpuservice::BackendObject &object,
                                                      const gpuservice::Presentation &request,
                                                      std::function<void()> shown) {
  using gpuservice::Presented;
  // Every context and buffer of the service is one of this driver's.
  auto &xe = static_cast<XeContext &>(context);
  auto memory = static_cast<XeContext::Object &>(object).memory;
  auto &display = gpu_.display();
  auto &buffer = *memory->buffer;
  auto width = display.width();
  auto height = display.height();
  auto stride = uint64_t{request.stride};
  auto compressed = request.modifier == I915_FORMAT_MOD_4_TILED_LNL_CCS;
  auto tiled = compressed || (request.modifier == I915_FORMAT_MOD_4_TILED);
  auto unit = tiled ? reg::kPlaneTileStrideUnit : reg::kPlaneStrideUnit;
  // A tiled surface's rows come in whole tiles, and it starts on one.
  auto rows = tiled ? (height + kTileRows - 1) / kTileRows * kTileRows : height;
  auto alignment = tiled ? kTileBytes : kScanoutAlignment;
  auto format = request.format == DESKTOP_GPU_FORMAT_A2R10G10B10 ? reg::kPlaneFormatXrgb2101010
                                                                 : reg::kPlaneFormatXrgb8888;
  if ((request.output != 0) || (request.width != width) || (request.height != height) ||
      ((request.format != DESKTOP_GPU_FORMAT_B8G8R8A8) &&
       (request.format != DESKTOP_GPU_FORMAT_B8G8R8X8) &&
       (request.format != DESKTOP_GPU_FORMAT_A2R10G10B10)) ||
      (!tiled && (request.modifier != DRM_FORMAT_MOD_LINEAR)) || request.metaOffset ||
      request.metaPitch || (stride % unit) || (stride < uint64_t{width} * 4) ||
      (stride > kMaxStride) || (stride / unit > reg::kPlaneStrideMask) ||
      (request.offset % alignment) || (request.offset > buffer.size()) ||
      (stride * rows > buffer.size() - request.offset) || memory->vm ||
      (compressed && (!gpu_.flatCcs() || !memory->compressible))) {
    co_return Presented{.error = SystemCallError::kInvalid};
  }
  if (compressed && !(co_await gpu_.flatCcs()->clear(buffer, memory->ccsCleared))) {
    co_return Presented{.error = SystemCallError::kUnexpected};
  }

  Presenting::Image image{.surface = {.stride = static_cast<uint32_t>(stride),
                                      .format = format,
                                      .tiled = tiled,
                                      .compressed = compressed},
                          .keep = memory,
                          .owner = &xe};
  if (tiled) {
    auto columns = static_cast<uint32_t>(stride / kTileWidth);
    auto tileRows = static_cast<uint32_t>(rows / kTileRows);
    if (!memory->table || !memory->table->maps(request.offset, columns, tileRows)) {
      auto table = mapTiles(gpu_.memory(), buffer, request.offset, columns, tileRows);
      if (!table) {
        co_return Presented{.error = SystemCallError::kNoMemory};
      }
      memory->table = std::move(table);
    }
    image.surface.address = memory->table->address;
    // The image holds the table it is shown through, which a later present laid out another way
    // replaces in the memory.
    image.keep = std::make_shared<
        std::pair<std::shared_ptr<XeContext::ClientMemory>, std::shared_ptr<DisplayTable>>>(
        memory, memory->table);
  } else if (!memory->scanout) {
    auto &ggtt = gpu_.memory().ggtt();
    auto address = ggtt.reserve(buffer.size(), kScanoutAlignment);
    if (!address) {
      base::logWarning("GPU: no GGTT space to scan out a %llu KB buffer.",
                       static_cast<unsigned long long>(buffer.size() >> 10));
      co_return Presented{.error = SystemCallError::kNoMemory};
    }
    std::vector<uint64_t> pages(buffer.size() / ppgtt::kPage);
    for (size_t page = 0; page < pages.size(); ++page) {
      pages[page] = buffer.deviceAddress(page * ppgtt::kPage);
    }
    // Uncached, as xe maps what the display reads; the display does not snoop either way.
    ggtt.map(*address, pages, true);
    memory->ggtt = &ggtt;
    memory->scanout = *address;
  }
  if (!tiled) {
    image.surface.address = memory->scanout + static_cast<uint32_t>(request.offset);
  }

  auto sequence = xe.progress_.nextSequence(kPresentTimeline);
  // The context lets go of what it showed before it closes (XeContext::close), after any present
  // already waiting for the display, which takes them in turn, so it outlives the flip.
  auto error =
      co_await display.present(std::move(image), [&xe, sequence, shown = std::move(shown)] {
        xe.progress_.complete(kPresentTimeline, sequence);
        shown();
      });
  if (error != SystemCallError::kSuccess) {
    co_return Presented{.error = error};
  }
  const auto &application = xe.owner_;
  if ((shownApplication_ != application) || (shownModifier_ != request.modifier)) {
    shownApplication_ = application;
    shownModifier_ = request.modifier;
    base::logInfo("GPU: the panel shows %s's buffers, %s.",
                  application.empty() ? "a client" : application.c_str(),
                  compressed ? "compressed Tile4" : (tiled ? "Tile4" : "linear"));
  }
  co_return Presented{.error = SystemCallError::kSuccess, .sequence = sequence};
}

void XeBackend::retire(gpuservice::Server &server) {
  server.visit([](gpuservice::BackendContext &context, const gpuservice::Client &) {
    static_cast<XeContext &>(context).retire();
  });
}

std::optional<gpuservice::Client> XeBackend::clientOf(gpuservice::Server &server,
                                                      const Queue &queue) {
  std::optional<gpuservice::Client> found;
  server.visit([&](gpuservice::BackendContext &context, const gpuservice::Client &client) {
    const auto &queues = static_cast<XeContext &>(context).queues_;
    if (!found && std::any_of(queues.begin(), queues.end(), [&queue](const auto &entry) {
          return entry.second.queue.get() == &queue;
        })) {
      found = client;
    }
  });
  return found;
}

XeContext::XeContext(XeBackend &backend, gpuservice::Client client)
    : backend_(backend), gpu_(backend.gpu()), client_(std::move(client)), owner_(client_.owner()) {
  progress_.onLost([this] {
    if (auto *shared = this->shared()) {
      __atomic_fetch_add(&shared->async_error, 1u, __ATOMIC_RELEASE);
      __atomic_store_n(&shared->banned_timelines, ~uint64_t{0}, __ATOMIC_RELEASE);
    }
  });
}

XeContext::~XeContext() { disown(); }

void XeContext::disown() {
  // Attached resources and mappings may hold another context's memory, which still counts there.
  auto disown = [this](ClientMemory &memory) {
    if (memory.owner == this) {
      memory.owner = nullptr;
    }
  };
  for (auto &[id, object] : objects_) {
    disown(*object->memory);
  }
  for (auto &[id, memory] : unclaimed_) {
    disown(*memory);
  }
  for (auto &[id, entry] : vms_) {
    for (auto &[start, mapping] : entry.mappings) {
      if (mapping.memory) {
        disown(*mapping.memory);
      }
    }
  }
}

XeContext::ClientMemory::~ClientMemory() {
  if (owner && buffer) {
    owner->used_ -= buffer->size();
  }
  if (scanout) {
    ggtt->unmap(scanout, buffer->size());
    ggtt->release(scanout, buffer->size());
  }
}

std::string XeContext::describe() const {
  return "with " + std::to_string(vms_.size()) + " VMs and " + std::to_string(queues_.size()) +
         " exec queues";
}

desktop_xe_shared *XeContext::shared() const {
  return reinterpret_cast<desktop_xe_shared *>(sharedHeader());
}

const base::Pageset *XeContext::createResponses(uint64_t size) {
  const auto *pages = mapResponses(size, sizeof(desktop_xe_shared));
  if (pages && lost_) {
    shared()->async_error = 1;
    shared()->banned_timelines = ~uint64_t{0};
  }
  return pages;
}

base::Async<std::optional<uint32_t>> XeContext::execute(std::span<const uint8_t> bytes,
                                                        uint32_t timeline) {
  if (closing_ || (timeline >= XeBackend::kPresentTimeline)) {
    co_return std::nullopt;
  }
  std::optional<uint32_t> submitted;
  if (!co_await runCommands(bytes, timeline, submitted)) {
    co_return std::nullopt;
  }
  if (!timeline) {
    auto sequence = progress_.nextSequence(0);
    progress_.complete(0, sequence);
    co_return sequence;
  }
  co_return submitted;
}

uint32_t XeContext::requestSize(uint32_t command) const {
  switch (command) {
  case DESKTOP_XE_NOP:
    return sizeof(desktop_xe_request);
  case DESKTOP_XE_DEVICE_QUERY:
    return sizeof(desktop_xe_device_query);
  case DESKTOP_XE_GEM_CREATE:
    return sizeof(desktop_xe_gem_create);
  case DESKTOP_XE_VM_CREATE:
    return sizeof(desktop_xe_vm_create);
  case DESKTOP_XE_VM_DESTROY:
    return sizeof(desktop_xe_vm_destroy);
  case DESKTOP_XE_VM_BIND:
    return sizeof(desktop_xe_vm_bind);
  case DESKTOP_XE_EXEC_QUEUE_CREATE:
    return sizeof(desktop_xe_exec_queue_create);
  case DESKTOP_XE_EXEC_QUEUE_DESTROY:
    return sizeof(desktop_xe_exec_queue_destroy);
  case DESKTOP_XE_EXEC_QUEUE_GET_PROPERTY:
    return sizeof(desktop_xe_exec_queue_get_property);
  case DESKTOP_XE_EXEC:
    return sizeof(desktop_xe_exec);
  default:
    return 0;
  }
}

base::Async<int> XeContext::runCommand(const gpuservice::VdrmRequest &header,
                                       const uint8_t *command, uint32_t timeline,
                                       std::optional<uint32_t> &submitted) {
  // Only binds and execs run on a queue's timeline; everything else is answered at once.
  if (timeline && (header.cmd != DESKTOP_XE_VM_BIND) && (header.cmd != DESKTOP_XE_EXEC)) {
    co_return -EINVAL;
  }
  switch (header.cmd) {
  case DESKTOP_XE_NOP:
    co_return 0;
  case DESKTOP_XE_DEVICE_QUERY:
    co_return deviceQuery(header, command);
  case DESKTOP_XE_GEM_CREATE:
    co_return gemCreate(command);
  case DESKTOP_XE_VM_CREATE:
    co_return vmCreate(command);
  case DESKTOP_XE_VM_DESTROY:
    co_return co_await vmDestroy(command);
  case DESKTOP_XE_VM_BIND:
    co_return co_await vmBind(header, command, timeline, submitted);
  case DESKTOP_XE_EXEC_QUEUE_CREATE:
    co_return execQueueCreate(header, command);
  case DESKTOP_XE_EXEC_QUEUE_DESTROY:
    co_return co_await execQueueDestroy(command);
  case DESKTOP_XE_EXEC_QUEUE_GET_PROPERTY:
    co_return execQueueGetProperty(command);
  case DESKTOP_XE_EXEC:
    co_return co_await exec(command, timeline, submitted);
  default:
    co_return -EINVAL;
  }
}

xe::Description XeContext::description() const {
  xe::Description description;
  description.deviceId = gpu_.deviceId();
  description.revision = gpu_.revision();
  description.referenceClock = gpu_.referenceClock();
  description.facts = gpu_.facts();
  description.euMask = gpu_.euMask();
  for (uint16_t gt = 0; gt < 2; ++gt) {
    for (const auto &engine : gpu_.setups()[gt].engines) {
      auto engineClass = xe::clientClass(engine.engineClass);
      if (engineClass && offered(engine)) {
        description.engines.push_back(
            {*engineClass, static_cast<uint16_t>(engine.logicalInstance), gt});
      }
    }
  }
  description.memoryTotal = backend_.memoryLimit();
  description.memoryUsed = used_;
  description.hwconfig = gpu_.hwconfig();
  description.submissionVersion = gpu_.submissionVersion();
  description.maxPriority = client_.display ? kPriorityHigh : kPriorityNormal;
  description.compression = gpu_.flatCcs() != nullptr;
  if (const auto *huc = gpu_.huc(); huc && huc->running()) {
    const auto &firmware = huc->firmware();
    description.hucVersion = (uint32_t{firmware.major} << 16) | ((firmware.minor & 0xffu) << 8) |
                             (firmware.patch & 0xffu);
  }
  return description;
}

// The engine a client names by xe's class, its number in the class and its GT, if offered.
std::optional<std::pair<unsigned, const gt::Engine *>>
XeContext::engine(const desktop_xe_engine &named) const {
  if (named.gt_id > 1) {
    return std::nullopt;
  }
  for (const auto &engine : gpu_.setups()[named.gt_id].engines) {
    auto engineClass = xe::clientClass(engine.engineClass);
    if (engineClass && (*engineClass == named.engine_class) &&
        (engine.logicalInstance == named.engine_instance) && offered(engine)) {
      return std::pair<unsigned, const gt::Engine *>{named.gt_id, &engine};
    }
  }
  return std::nullopt;
}

// ENGINE_CYCLES: the engine's timestamp, and the clock asked for just before it was read and how
// long the read took (xe's __read_timestamps).
int32_t XeContext::engineCycles(std::span<const uint8_t> in, std::vector<uint8_t> &out) {
  drm_xe_query_engine_cycles cycles{};
  if (in.size() < sizeof(cycles)) {
    return -EINVAL;
  }
  std::memcpy(&cycles, in.data(), sizeof(cycles));
  auto found = engine({.engine_class = cycles.eci.engine_class,
                       .engine_instance = cycles.eci.engine_instance,
                       .gt_id = cycles.eci.gt_id});
  if (!found) {
    return -EINVAL;
  }
  timespec before{};
  timespec after{};
  if (clock_gettime(cycles.clockid, &before)) {
    return -EINVAL;
  }
  auto timestamp = gpu_.timestamp(found->first, *found->second);
  clock_gettime(cycles.clockid, &after);
  if (!timestamp) {
    return -EIO;
  }
  cycles.engine_cycles = *timestamp;
  cycles.cpu_timestamp = static_cast<uint64_t>(nanoseconds(before));
  cycles.cpu_delta = static_cast<uint64_t>(nanoseconds(after) - nanoseconds(before));
  cycles.width = 64;
  auto *bytes = reinterpret_cast<const uint8_t *>(&cycles);
  out.assign(bytes, bytes + sizeof(cycles));
  return 0;
}

int XeContext::deviceQuery(const gpuservice::VdrmRequest &header, const uint8_t *command) {
  const auto &request = as<desktop_xe_device_query>(command);
  if (header.len < sizeof(request) + uint64_t{request.in_size}) {
    return -EINVAL;
  }
  std::span<const uint8_t> in(request.in, request.in_size);
  std::vector<uint8_t> payload;
  int32_t error = 0;
  if (request.query == DRM_XE_DEVICE_QUERY_ENGINE_CYCLES) {
    error = engineCycles(in, payload);
  } else if (auto answer = xe::answer(description(), request.query, in, error)) {
    payload = std::move(*answer);
  }
  uint32_t length = 0;
  if (!error && (request.offset > payload.size())) {
    error = -EINVAL;
  }
  if (!error) {
    length =
        static_cast<uint32_t>(std::min<uint64_t>(request.size, payload.size() - request.offset));
  }
  auto bytes = answer(sizeof(desktop_xe_device_query_response) + length);
  auto *response = reinterpret_cast<desktop_xe_device_query_response *>(bytes.data());
  response->ret = error;
  response->total_size = static_cast<uint32_t>(payload.size());
  response->len = length;
  if (length) {
    std::memcpy(response->payload, payload.data() + request.offset, length);
  }
  return 0;
}

int XeContext::gemCreate(const uint8_t *command) {
  const auto &request = as<desktop_xe_gem_create>(command);
  auto &response = answer<desktop_xe_gem_create_response>();
  constexpr uint32_t kFlags =
      DRM_XE_GEM_CREATE_FLAG_SCANOUT | DRM_XE_GEM_CREATE_FLAG_NO_COMPRESSION;
  auto size = (request.size + ppgtt::kPage - 1) & ~(ppgtt::kPage - 1);
  if (!request.blob_id || unclaimed_.contains(request.blob_id) || !size ||
      (request.placement != kSystemPlacement) || (request.flags & ~kFlags) ||
      ((request.cpu_caching != DRM_XE_GEM_CPU_CACHING_WB) &&
       (request.cpu_caching != DRM_XE_GEM_CPU_CACHING_WC))) {
    response.ret = -EINVAL;
    return 0;
  }
  if (request.vm_id && !vms_.contains(request.vm_id)) {
    response.ret = -ENOENT;
    return 0;
  }
  auto limit = backend_.memoryLimit();
  if ((size > limit) || (used_ > limit - size)) {
    base::logWarning(
        "No %llu KB GPU buffer for %s: it holds %llu of the %llu MB of system memory "
        "it may.",
        static_cast<unsigned long long>(size >> 10), owner_.empty() ? "a client" : owner_.c_str(),
        static_cast<unsigned long long>(used_ >> 20), static_cast<unsigned long long>(limit >> 20));
    response.ret = -ENOMEM;
    return 0;
  }
  auto buffer = gpu_.memory().allocateClient(size, client_.payer.get());
  if (!buffer) {
    response.ret = -ENOMEM;
    return 0;
  }
  auto memory = std::make_shared<ClientMemory>();
  memory->buffer = std::move(buffer);
  memory->vm = request.vm_id;
  memory->owner = this;
  memory->compressible = !(request.flags & DRM_XE_GEM_CREATE_FLAG_NO_COMPRESSION);
  used_ += size;
  unclaimed_[request.blob_id] = std::move(memory);
  response.size = size;
  return 0;
}

gpuservice::BackendObject *XeContext::claim(uint64_t blobId, uint64_t size, uint32_t resourceId) {
  if (blobId >> 32) {
    return nullptr;
  }
  auto found = unclaimed_.find(static_cast<uint32_t>(blobId));
  if ((found == unclaimed_.end()) || (size > found->second->buffer->size())) {
    return nullptr;
  }
  auto object = std::make_unique<Object>();
  object->memory = std::move(found->second);
  unclaimed_.erase(found);
  object->resourceId = resourceId;
  auto *claimed = object.get();
  objects_[claimed->resourceId] = std::move(object);
  return claimed;
}

gpuservice::BackendObject *XeContext::attach(const gpuservice::BackendContext &,
                                             const gpuservice::BackendObject &foreign,
                                             uint32_t resourceId) {
  // Every context of the service is one of this backend's.
  const auto &object = static_cast<const Object &>(foreign);
  // A buffer private to a VM is never shared.
  if (!object.memory || object.memory->vm) {
    return nullptr;
  }
  auto attached = std::make_unique<Object>();
  attached->memory = object.memory;
  attached->resourceId = resourceId;
  auto *result = attached.get();
  objects_[result->resourceId] = std::move(attached);
  return result;
}

// Write-back even for DRM_XE_GEM_CPU_CACHING_WC: the kernel maps RAM only write-back, since its
// direct map covers the same pages, and mappings refuse PAT indices the GPU does not snoop
// through, so the processor's caches stay coherent with the GPU.
const base::Pageset *XeContext::view(gpuservice::BackendObject &backendObject, MemoryCache &cache) {
  auto &object = static_cast<Object &>(backendObject);
  cache = MemoryCache::kWriteBack;
  return &object.memory->buffer->pages();
}

// The memory goes once no mapping holds it either; mappings last until unmapped, after the jobs
// that may use them.
void XeContext::release(uint32_t resourceId) { objects_.erase(resourceId); }

int XeContext::vmCreate(const uint8_t *command) {
  const auto &request = as<desktop_xe_vm_create>(command);
  auto &response = answer<desktop_xe_vm_create_response>();
  if (request.flags & ~uint32_t{DRM_XE_VM_CREATE_FLAG_SCRATCH_PAGE}) {
    response.ret = -EINVAL;
    return 0;
  }
  auto vm = Vm::create(gpu_.memory(), gpu_.gucs(), gpu_.nextAsid(),
                       request.flags & DRM_XE_VM_CREATE_FLAG_SCRATCH_PAGE);
  if (!vm) {
    response.ret = -ENOMEM;
    return 0;
  }
  auto id = nextVm_++;
  vms_[id].vm = std::move(vm);
  response.vm_id = id;
  return 0;
}

base::Async<int> XeContext::vmDestroy(const uint8_t *command) {
  const auto &request = as<desktop_xe_vm_destroy>(command);
  auto &response = answer<desktop_xe_result>();
  auto found = vms_.find(request.vm_id);
  if (found == vms_.end()) {
    response.ret = -ENOENT;
    co_return 0;
  }
  if (std::any_of(queues_.begin(), queues_.end(),
                  [&](const auto &queue) { return queue.second.vm == request.vm_id; })) {
    response.ret = -EBUSY;
    co_return 0;
  }
  // No queue runs in it, so its translations go with its ASID, which is not reused.
  vms_.erase(found);
  co_return 0;
}

base::Async<int> XeContext::unmapRange(VmEntry &entry, uint64_t address, uint64_t size) {
  auto end = address + size;
  auto first = entry.mappings.upper_bound(address);
  if ((first != entry.mappings.begin()) &&
      (std::prev(first)->first + std::prev(first)->second.size > address)) {
    --first;
  }
  if ((first == entry.mappings.end()) || (first->first >= end)) {
    co_return 0;
  }
  if (!(co_await entry.vm->unmap(address, size))) {
    co_return -EIO;
  }
  // Keep the parts of mappings outside the range.
  std::vector<std::pair<uint64_t, Mapping>> kept;
  for (auto it = first; (it != entry.mappings.end()) && (it->first < end);) {
    auto start = it->first;
    auto mapping = std::move(it->second);
    it = entry.mappings.erase(it);
    if (start < address) {
      kept.push_back(
          {start, {.size = address - start, .offset = mapping.offset, .memory = mapping.memory}});
    }
    if (start + mapping.size > end) {
      kept.push_back({end,
                      {.size = start + mapping.size - end,
                       .offset = mapping.offset + (end - start),
                       .memory = mapping.memory}});
    }
  }
  for (auto &[start, mapping] : kept) {
    entry.mappings[start] = std::move(mapping);
  }
  co_return 0;
}

base::Async<int> XeContext::vmBind(const gpuservice::VdrmRequest &header, const uint8_t *command,
                                   uint32_t timeline, std::optional<uint32_t> &submitted) {
  const auto &request = as<desktop_xe_vm_bind>(command);
  if (header.len < sizeof(request) + uint64_t{request.num_binds} * sizeof(desktop_xe_bind_op)) {
    co_return -EINVAL;
  }
  auto &response = answer<desktop_xe_result>();
  auto vm = vms_.find(request.vm_id);
  if (vm == vms_.end()) {
    response.ret = -ENOENT;
    co_return 0;
  }
  // On a bind queue's timeline, or timeline 0 without one.
  if (request.exec_queue_id) {
    auto queue = queues_.find(request.exec_queue_id);
    if ((queue == queues_.end()) || queue->second.queue || (queue->second.timeline != timeline) ||
        (queue->second.vm != request.vm_id)) {
      co_return -EINVAL;
    }
  } else if (timeline) {
    co_return -EINVAL;
  }

  constexpr uint32_t kFlags = DRM_XE_VM_BIND_FLAG_NULL | DRM_XE_VM_BIND_FLAG_DUMPABLE;
  auto &entry = vm->second;
  int32_t error = 0;
  for (uint32_t index = 0; (index < request.num_binds) && !error; ++index) {
    const auto &op = request.ops[index];
    bool aligned = !(op.addr % ppgtt::kPage) && !(op.range % ppgtt::kPage) &&
                   !(op.obj_offset % ppgtt::kPage) && (op.addr < ppgtt::kAddressLimit) &&
                   (op.range <= ppgtt::kAddressLimit - op.addr);
    if ((op.flags & ~kFlags) ||
        ((op.op != DRM_XE_VM_BIND_OP_UNMAP_ALL) && (!op.range || !aligned))) {
      error = -EINVAL;
      break;
    }
    switch (op.op) {
    case DRM_XE_VM_BIND_OP_MAP: {
      if (op.flags & DRM_XE_VM_BIND_FLAG_NULL) {
        if (op.res_id) {
          error = -EINVAL;
          break;
        }
        error = co_await unmapRange(entry, op.addr, op.range);
        if (!error && !entry.vm->mapNull(op.addr, op.range)) {
          error = -ENOMEM;
        }
        if (!error) {
          entry.mappings[op.addr] = {.size = op.range};
        }
        break;
      }
      auto object = objects_.find(op.res_id);
      if (object == objects_.end()) {
        error = -ENOENT;
        break;
      }
      auto memory = object->second->memory;
      if ((memory->vm && (memory->vm != request.vm_id)) ||
          (op.obj_offset > memory->buffer->size()) ||
          (op.range > memory->buffer->size() - op.obj_offset)) {
        error = -EINVAL;
        break;
      }
      if (ppgtt::patProblem(op.pat_index)) {
        error = -EINVAL;
        break;
      }
      // Compressed only where the driver offers compression and the memory allows it, and once
      // the memory's flat CCS is cleared.
      if (ppgtt::compressed(op.pat_index)) {
        auto *ccs = gpu_.flatCcs();
        if (!ccs || !memory->compressible) {
          error = -EINVAL;
          break;
        }
        if (!(co_await ccs->clear(*memory->buffer, memory->ccsCleared))) {
          error = -EIO;
          break;
        }
      }
      error = co_await unmapRange(entry, op.addr, op.range);
      if (!error &&
          !entry.vm->map(op.addr, *memory->buffer, op.obj_offset, op.range, op.pat_index, false)) {
        error = -ENOMEM;
      }
      if (!error) {
        entry.mappings[op.addr] = {.size = op.range, .offset = op.obj_offset, .memory = memory};
      }
      break;
    }
    case DRM_XE_VM_BIND_OP_UNMAP:
      error = co_await unmapRange(entry, op.addr, op.range);
      break;
    case DRM_XE_VM_BIND_OP_UNMAP_ALL: {
      auto object = objects_.find(op.res_id);
      if (object == objects_.end()) {
        error = -ENOENT;
        break;
      }
      std::vector<std::pair<uint64_t, uint64_t>> ranges;
      for (const auto &[start, mapping] : entry.mappings) {
        if (mapping.memory == object->second->memory) {
          ranges.emplace_back(start, mapping.size);
        }
      }
      for (auto [start, size] : ranges) {
        if ((error = co_await unmapRange(entry, start, size))) {
          break;
        }
      }
      break;
    }
    default:
      error = -EINVAL; // user pointers and prefetching are not offered
      break;
    }
  }
  response.ret = error;
  if (timeline) {
    // Done once answered, in the bind queue's order.
    auto sequence = progress_.nextSequence(timeline);
    progress_.complete(timeline, sequence);
    submitted = sequence;
  }
  co_return 0;
}

int XeContext::execQueueCreate(const gpuservice::VdrmRequest &header, const uint8_t *command) {
  const auto &request = as<desktop_xe_exec_queue_create>(command);
  uint64_t placements = uint64_t{request.width} * request.num_placements;
  if (header.len < sizeof(request) + placements * sizeof(desktop_xe_engine)) {
    return -EINVAL;
  }
  auto &response = answer<desktop_xe_exec_queue_create_response>();
  auto vm = vms_.find(request.vm_id);
  if (vm == vms_.end()) {
    response.ret = -ENOENT;
    return 0;
  }
  if ((request.width != 1) || !request.num_placements || request.flags) {
    response.ret = -EINVAL;
    return 0;
  }
  auto engineClass = request.instances[0].engine_class;
  for (uint32_t index = 1; index < placements; ++index) {
    if (request.instances[index].engine_class != engineClass) {
      response.ret = -EINVAL;
      return 0;
    }
  }
  auto highest = client_.display ? kPriorityHigh : kPriorityNormal;
  if (request.priority > highest) {
    response.ret = -EPERM;
    return 0;
  }
  // The lowest timeline no queue has, below the one presenting completes on.
  uint32_t timeline = 1;
  while ((timeline < XeBackend::kPresentTimeline) &&
         std::any_of(queues_.begin(), queues_.end(),
                     [timeline](const auto &queue) { return queue.second.timeline == timeline; })) {
    ++timeline;
  }
  if (timeline >= XeBackend::kPresentTimeline) {
    response.ret = -ENOSPC;
    return 0;
  }

  QueueEntry entry;
  entry.vm = request.vm_id;
  entry.timeline = timeline;
  if (engineClass != DRM_XE_ENGINE_CLASS_VM_BIND) {
    // The first placement offered; the GuC does not balance one queue across engines here.
    std::optional<std::pair<unsigned, const gt::Engine *>> found;
    for (uint32_t index = 0; (index < placements) && !found; ++index) {
      found = engine(request.instances[index]);
    }
    if (!found) {
      response.ret = -EINVAL;
      return 0;
    }
    entry.queue = gpu_.submission(found->first)
                      .createQueue(*found->second, vm->second.vm.get(),
                                   gucPriority(request.priority), owner_);
    if (!entry.queue) {
      response.ret = -ENOMEM;
      return 0;
    }
  }
  auto id = nextQueue_++;
  queues_[id] = std::move(entry);
  response.exec_queue_id = id;
  response.timeline = timeline;
  return 0;
}

// Waits for the queue's jobs, then has the GuC forget its context.
base::Async<int> XeContext::retireQueue(QueueEntry &entry) {
  if (entry.queue) {
    if (!entry.pending.empty()) {
      (void)co_await entry.queue->wait(entry.pending.back().first, kDrainLimit);
    }
    retire();
    (void)co_await entry.queue->retire();
    entry.queue.reset();
  }
  co_return 0;
}

base::Async<int> XeContext::execQueueDestroy(const uint8_t *command) {
  const auto &request = as<desktop_xe_exec_queue_destroy>(command);
  auto &response = answer<desktop_xe_result>();
  auto found = queues_.find(request.exec_queue_id);
  if (found == queues_.end()) {
    response.ret = -ENOENT;
    co_return 0;
  }
  (void)co_await retireQueue(found->second);
  queues_.erase(request.exec_queue_id);
  co_return 0;
}

int XeContext::execQueueGetProperty(const uint8_t *command) {
  const auto &request = as<desktop_xe_exec_queue_get_property>(command);
  auto &response = answer<desktop_xe_exec_queue_get_property_response>();
  auto found = queues_.find(request.exec_queue_id);
  if (found == queues_.end()) {
    response.ret = -ENOENT;
    return 0;
  }
  if (request.property != DRM_XE_EXEC_QUEUE_GET_PROPERTY_BAN) {
    response.ret = -EINVAL;
    return 0;
  }
  response.value = (found->second.banned || lost_) ? 1 : 0;
  return 0;
}

// Unanswered: one that cannot run fails the submission, and a job the GPU could not finish bans
// its queue.
base::Async<int> XeContext::exec(const uint8_t *command, uint32_t timeline,
                                 std::optional<uint32_t> &submitted) {
  const auto &request = as<desktop_xe_exec>(command);
  auto found = queues_.find(request.exec_queue_id);
  if ((found == queues_.end()) || !found->second.queue || (found->second.timeline != timeline) ||
      (request.num_batch_buffer > 1)) {
    co_return -EINVAL;
  }
  auto &entry = found->second;
  if (entry.banned || lost_) {
    co_return -ECANCELED;
  }
  auto &queue = *entry.queue;
  if (!request.num_batch_buffer) {
    // Completes once everything before it on the queue has.
    auto sequence = progress_.nextSequence(timeline);
    if (entry.pending.empty()) {
      progress_.complete(timeline, sequence);
    } else {
      entry.pending.push_back({queue.submitted(), sequence});
    }
    submitted = sequence;
    co_return 0;
  }
  // Room may come as a GT reset holds the device, which submits nothing until the GT is back.
  auto &device = backend_.device();
  while ((!queue.hasRoom() || device.held) && !queue.lost() && !lost_) {
    if (device.held) {
      co_await device.untilAwake();
    } else {
      co_await device.retired;
    }
  }
  auto seqno = queue.submit(request.address);
  if (!seqno) {
    ban(entry);
    co_return -EIO;
  }
  auto sequence = progress_.nextSequence(timeline);
  entry.pending.push_back({*seqno, sequence});
  submitted = sequence;
  co_return 0;
}

void XeContext::ban(QueueEntry &entry) {
  if (entry.banned) {
    return;
  }
  entry.banned = true;
  if (auto *shared = this->shared()) {
    __atomic_fetch_or(&shared->banned_timelines, uint64_t{1} << entry.timeline, __ATOMIC_RELEASE);
  }
  base::logWarning("GPU: %s's queue on timeline %u was reset; its context is lost.",
                   owner_.empty() ? "a client" : owner_.c_str(), entry.timeline);
  lose();
}

void XeContext::retire() {
  for (auto &[id, entry] : queues_) {
    if (!entry.queue) {
      continue;
    }
    while (!entry.pending.empty() && entry.queue->finished(entry.pending.front().first)) {
      progress_.complete(entry.timeline, entry.pending.front().second);
      entry.pending.pop_front();
    }
    if (entry.queue->lost()) {
      ban(entry);
    }
  }
}

void XeContext::lose() {
  if (lost_) {
    return;
  }
  lost_ = true;
  progress_.lose();
}

base::Async<bool> XeContext::close() {
  closing_ = true;
  (void)co_await gpu_.display().release(this);
  for (auto &[id, entry] : queues_) {
    (void)co_await retireQueue(entry);
  }
  queues_.clear();
  disown();
  // No context runs in the VMs now.
  vms_.clear();
  objects_.clear();
  unclaimed_.clear();
  releaseResponses();
  co_return true;
}
} // namespace desktop::intel_gpu
