/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The computer's GPU for Linux's programs
 *   Desktop VM Manager
 **********************************************************/
#include "gpu.h"
#include "aperture.h"
#include <algorithm>
#include <base/clock.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/futex.h>
#include <base/system/pageset.h>
#include <chrono>
#include <device.rpc.h>
#include <gpu.rpc.h>
#include <service_registry.rpc.h>
#include <string.h>
#include <thread>
#include <utility>

namespace desktop::vms::worker {

std::shared_ptr<HostGpu> HostGpu::open() {
  auto gpu = std::make_shared<HostGpu>();
  return gpu->connect() ? gpu : nullptr;
}

bool HostGpu::connect() {
  auto opened = base::openService("devices");
  if (!opened.ok()) {
    return false;
  }
  base::rpc::Client devices(opened.handles.service.take(), rpc::DeviceRegistry::kInterfaceId);
  rpc::DeviceRegistry::Client registry(devices);
  auto list = registry.listRequest();
  list.setClass("gpu");
  auto listed = list.send().wait();
  if (!listed.ok()) {
    return false;
  }
  for (auto name : listed.results().getDevices()) {
    auto request = registry.openRequest();
    request.setName(name);
    auto device = request.send().wait();
    if (!device.ok()) {
      continue;
    }
    auto transport =
        std::make_shared<base::rpc::Client>(device.handles.device.take(), rpc::Gpu::kInterfaceId);
    auto answer = rpc::Gpu::Client(*transport).capabilitiesRequest().send().wait();
    if (!answer.ok()) {
      continue;
    }
    auto capabilities = answer.results();
    auto protocol = capabilities.getProtocol();
    if ((protocol != ::GpuProtocol::AMDGPU_NATIVE) && (protocol != ::GpuProtocol::XE_NATIVE)) {
      continue;
    }
    auto data = capabilities.getCapset();
    std::vector<uint8_t> capset(data.begin(), data.end());
    // Linux keeps what it was told of the GPU as it started.
    if (protocol_ && ((protocol_ != static_cast<uint32_t>(protocol)) || (capset_ != capset) ||
                      (capsetVersion_ != capabilities.getCapsetVersion()))) {
      continue;
    }
    protocol_ = static_cast<uint32_t>(protocol);
    capset_ = std::move(capset);
    capsetVersion_ = capabilities.getCapsetVersion();
    timelines_ = std::min<uint32_t>(capabilities.getMaxTimelines(), DESKTOP_GPU_MAX_TIMELINES);
    // Kept as they were first told of, like the capset, which the same GPU's go with.
    if (layouts_.empty()) {
      for (auto modifier : capabilities.getPresentModifiers()) {
        layouts_.push_back(modifier);
      }
    }
    transport_ = std::move(transport);
    return true;
  }
  return false;
}

uint64_t HostGpu::identity() const {
  // FNV-1a.
  uint64_t hash = 0xcbf29ce484222325;
  auto add = [&hash](uint8_t byte) { hash = (hash ^ byte) * 0x100000001b3; };
  for (auto value : {protocol_, capsetVersion_}) {
    for (unsigned shift = 0; shift < 32; shift += 8) {
      add(static_cast<uint8_t>(value >> shift));
    }
  }
  for (auto byte : capset_) {
    add(byte);
  }
  return hash;
}

bool HostGpu::createContext(const std::string &name, base::Channel &context,
                            base::Pageset &progress) {
  std::shared_ptr<base::rpc::Client> transport;
  {
    std::lock_guard locked(lock_);
    if (base::connectionLost(*transport_) && !connect()) {
      base::logWarning("The GPU's driver has gone, so Linux's %s draws without it.", name.c_str());
      return false;
    }
    transport = transport_;
  }
  auto request = rpc::Gpu::Client(*transport).createContextRequest();
  request.setName(name.c_str());
  request.setTimelines(timelines_);
  auto answer = request.send().wait();
  if (!answer.ok()) {
    base::logWarning("The GPU's driver made no context for Linux's %s (%d).", name.c_str(),
                     static_cast<int>(answer.status()));
    return false;
  }
  context = answer.handles.context.take();
  progress = base::Pageset(answer.handles.progress.release());
  return true;
}

namespace virtio {
namespace {
// Features: contexts of a capset's kind, and buffers of the host's.
constexpr uint64_t kVirgl = uint64_t{1} << 0;
constexpr uint64_t kBlobs = uint64_t{1} << 3;
constexpr uint64_t kContextInit = uint64_t{1} << 4;

constexpr unsigned kControlQueue = 0;
constexpr unsigned kQueues = 2;

// The shared memory region Linux maps buffers in.
constexpr uint32_t kHostVisible = 1;

// VIRTGPU_DRM_CAPSET_DRM, the capset of native contexts.
constexpr uint32_t kNativeCapset = 6;
constexpr uint32_t kCapsetMask = 0xff;

// Requests.
constexpr uint32_t kResourceUnref = 0x102;
constexpr uint32_t kGetCapsetInfo = 0x108;
constexpr uint32_t kGetCapset = 0x109;
constexpr uint32_t kResourceCreateBlob = 0x10c;
constexpr uint32_t kContextCreate = 0x200;
constexpr uint32_t kContextDestroy = 0x201;
constexpr uint32_t kContextAttach = 0x202;
constexpr uint32_t kContextDetach = 0x203;
constexpr uint32_t kSubmit = 0x207;
constexpr uint32_t kResourceMapBlob = 0x208;
constexpr uint32_t kResourceUnmapBlob = 0x209;

// Answers.
constexpr uint32_t kOk = 0x1100;
constexpr uint32_t kOkCapsetInfo = 0x1102;
constexpr uint32_t kOkCapset = 0x1103;
constexpr uint32_t kOkMapInfo = 0x1106;
constexpr uint32_t kFailed = 0x1200;
constexpr uint32_t kNoSuchResource = 0x1203;
constexpr uint32_t kNoSuchContext = 0x1204;
constexpr uint32_t kInvalidParameter = 0x1205;

// A header's flags: the answer signals its fence, which is on the context's ring the header names.
constexpr uint32_t kFenced = 1u << 0;
constexpr uint32_t kRing = 1u << 1;

// What requests carry after their header.
struct CapsetInfoRequest {
  uint32_t index;
  uint32_t unused;
};
struct CapsetInfo {
  uint32_t id;
  uint32_t version;
  uint32_t size;
  uint32_t unused;
};
struct CapsetRequest {
  uint32_t id;
  uint32_t version;
};
struct ContextRequest {
  uint32_t nameLength;
  uint32_t kind;
  char name[64];
};
struct ResourceRequest {
  uint32_t resource;
  uint32_t unused;
};
struct BlobRequest {
  uint32_t resource;
  uint32_t memory;
  uint32_t flags;
  uint32_t entries;
  uint64_t blob;
  uint64_t size;
};
struct MapRequest {
  uint32_t resource;
  uint32_t unused;
  uint64_t offset;
};
struct MapInfo {
  uint32_t cache;
  uint32_t unused;
};
struct SubmitRequest {
  uint32_t size;
  uint32_t unused;
};

// Where a submission's commands start.
constexpr size_t kHeaderSize = 24;
constexpr size_t kCommandsAt = kHeaderSize + sizeof(SubmitRequest);

// A blob of the host's, and one a program may map.
constexpr uint32_t kHostMemory = 2;
constexpr uint32_t kMappable = 1;

// How Linux is to map a buffer.
constexpr uint32_t kMapCached = 1;
constexpr uint32_t kMapUncached = 2;
constexpr uint32_t kMapWriteCombining = 3;

// What Mesa starts each command with (vdrm_ccmd_req in external/mesa/src/virtio/virtio-gpu), whose
// number the driver writes at the start of the response memory once it has run the command, and
// where its answer goes past where answers start. Both protocols' answers are a length and then
// the result, a negative errno, and both count what failed at kErrorsAt.
struct Command {
  uint32_t command;
  uint32_t length;
  uint32_t number;
  uint32_t answer;
};
constexpr uint32_t kNumberAt = 0;
constexpr uint32_t kAnswersStartAt = 4;
constexpr uint32_t kErrorsAt = 8;
constexpr uint32_t kResultAt = 4;
// Linux's ECANCELED, by which both drivers say a context is lost.
constexpr uint32_t kLostResult = static_cast<uint32_t>(-125);

// The most contexts Linux has at once. The driver allows a guest fewer, and refuses the rest.
constexpr size_t kMostContexts = 256;

// The most response memory a context has, which both drivers refuse more than.
constexpr uint64_t kMostResponses = uint64_t{16} << 20;

// How long the wait for a submission goes on before the driver is looked for: one that ended
// completes nothing more, and says so nowhere else.
constexpr auto kWatchSlice = std::chrono::milliseconds(100);

constexpr size_t kPage = 4096;

// Reads what follows a request's header. False if the request is shorter.
template <typename T> bool body(const Chain &chain, T &into) {
  return chain.read(kHeaderSize, &into, sizeof(into)) == sizeof(into);
}

// A resource's pages, and how they are to be mapped.
bool pagesOf(base::rpc::Client &transport, base::Pageset &pages, MemoryCache &cache) {
  auto answer = rpc::GpuResource::Client(transport).mapRequest().send().wait();
  if (!answer.ok()) {
    return false;
  }
  pages = base::Pageset(answer.handles.pages.release());
  cache = static_cast<MemoryCache>(answer.results().getCache());
  return true;
}

// Copies the first `size` bytes of `pages`, zeroes where the driver has taken them away. The copy
// is the kernel's, which fails where one of this process's would fault.
std::string copied(base::PagesetRef pages, size_t size) {
  std::string contents(size, '\0');
  try {
    auto source = base::Vmar::reserve(kCurrentAddressSpace, size);
    auto *from = reinterpret_cast<const void *>(source.map(
        pages, size, MemoryPermissions::kRead, MemoryCache::kWriteBack, 0, source.start()));
    auto copy = base::PagesetRef::create(size);
    copy.alloc(0, size);
    auto length = size;
    if (base::pagesetWrite(copy.handle(), 0, from, &length) == SystemCallError::kSuccess) {
      auto target = base::Vmar::reserve(kCurrentAddressSpace, size);
      memcpy(contents.data(),
             reinterpret_cast<const void *>(target.map(copy, size, MemoryPermissions::kRead,
                                                       MemoryCache::kWriteBack, 0, target.start())),
             size);
    }
  } catch (const std::exception &thrown) {
    base::logWarning("A GPU context's response memory could not be read: %s.", thrown.what());
  }
  return contents;
}

bool reached(const desktop_gpu_progress &progress, uint32_t timeline, uint32_t sequence) {
  auto completed = __atomic_load_n(&progress.completed[timeline], __ATOMIC_ACQUIRE);
  return static_cast<int32_t>(completed - sequence) >= 0;
}
} // namespace

Gpu::Gpu(Memory &memory, std::function<void()> raise, std::mutex &lock,
         std::shared_ptr<HostGpu> host, Aperture &aperture)
    : Device(kGpu, kVirgl | kBlobs | kContextInit | kIndirect, kQueues, memory, std::move(raise)),
      lock_(lock), host_(std::move(host)), aperture_(aperture) {
  static_assert(sizeof(Header) == kHeaderSize);
}

Gpu::~Gpu() = default;

uint32_t Gpu::configuration(uint64_t offset, unsigned size) {
  struct {
    uint32_t events = 0;
    uint32_t eventsClear = 0;
    uint32_t outputs = 0;
    uint32_t capsets = 1;
  } configuration;
  return field(&configuration, sizeof(configuration), offset, size);
}

bool Gpu::sharedMemory(uint32_t id, uint64_t &address, uint64_t &length) const {
  if (id != kHostVisible) {
    return false;
  }
  address = aperture_.address();
  length = Aperture::kSize;
  return true;
}

bool Gpu::worked() {
  return std::exchange(submitted_, false) ||
         std::any_of(serving_.begin(), serving_.end(),
                     [](const auto &context) { return !context->fences.empty(); });
}

void Gpu::notified(unsigned index) {
  Chain chain;
  while (queue(index).take(memory_, chain)) {
    if (index == kControlQueue) {
      take(std::move(chain));
      chain = Chain();
      continue;
    }
    // The cursor's queue: there is no output to show one on.
    queue(index).give(memory_, chain.head, 0);
  }
}

void Gpu::take(Chain chain) {
  Request request;
  request.chain = std::move(chain);
  request.turn = turn_;
  auto &header = request.header;
  if (request.chain.read(0, &header, sizeof(header)) != sizeof(header)) {
    header = {};
    answer(request, kInvalidParameter);
    return;
  }
  if ((header.flags & kFenced) && !(header.flags & kRing)) {
    request.place = nextPlace_++;
    places_.push_back({.number = request.place});
  }

  switch (header.type) {
  case kGetCapsetInfo: {
    CapsetInfoRequest asked;
    if (!body(request.chain, asked) || asked.index) {
      answer(request, kInvalidParameter);
      return;
    }
    CapsetInfo info = {kNativeCapset, host_->capsetVersion(),
                       static_cast<uint32_t>(host_->capset().size()), 0};
    answer(request, kOkCapsetInfo, &info, sizeof(info));
    return;
  }
  case kGetCapset: {
    CapsetRequest asked;
    if (!body(request.chain, asked) || (asked.id != kNativeCapset) ||
        (asked.version > host_->capsetVersion())) {
      answer(request, kInvalidParameter);
      return;
    }
    answer(request, kOkCapset, host_->capset().data(), host_->capset().size());
    return;
  }
  case kContextCreate:
    createContext(std::move(request));
    return;
  case kResourceCreateBlob:
    createBlob(std::move(request));
    return;
  case kContextDestroy:
  case kContextAttach:
  case kContextDetach:
  case kSubmit: {
    auto found = context(header.context);
    if (!found) {
      answer(request, kNoSuchContext);
      return;
    }
    if ((header.type == kContextAttach) || (header.type == kContextDetach)) {
      ResourceRequest named;
      request.resource = body(request.chain, named) ? resource(named.resource) : nullptr;
      if (!request.resource) {
        answer(request, kNoSuchResource);
        return;
      }
    }
    if (header.type == kContextDestroy) {
      found->ended = true;
      contexts_.erase(header.context);
    }
    give(found, std::move(request));
    return;
  }
  case kResourceMapBlob:
  case kResourceUnmapBlob:
  case kResourceUnref: {
    // For the thread of the context that made it, after whatever makes it.
    ResourceRequest named;
    request.resource = body(request.chain, named) ? resource(named.resource) : nullptr;
    if (!request.resource) {
      answer(request, kNoSuchResource);
      return;
    }
    if (header.type == kResourceUnref) {
      resources_.erase(named.resource);
    }
    auto owner = request.resource->owner;
    give(owner, std::move(request));
    return;
  }
  default:
    // Outputs, and the buffers of the guest's own memory they show, which Linux asks for none of.
    answer(request, kFailed);
    return;
  }
}

void Gpu::createContext(Request request) {
  ContextRequest asked;
  auto id = request.header.context;
  if (!body(request.chain, asked) || !id || contexts_.contains(id) ||
      ((asked.kind & kCapsetMask) != kNativeCapset) || (serving_.size() >= kMostContexts)) {
    answer(request, kInvalidParameter);
    return;
  }
  auto made = std::make_shared<Context>();
  made->id = id;
  for (size_t at = 0; at < std::min<size_t>(asked.nameLength, sizeof(asked.name) - 1); ++at) {
    auto letter = asked.name[at];
    if (!letter) {
      break;
    }
    made->name += ((letter >= ' ') && (letter <= '~')) ? letter : '?';
  }
  contexts_[id] = made;
  start(made);
  give(made, std::move(request));
}

void Gpu::createBlob(Request request) {
  BlobRequest asked;
  auto owner = context(request.header.context);
  if (!owner) {
    answer(request, kNoSuchContext);
    return;
  }
  if (!body(request.chain, asked) || !asked.resource || resources_.contains(asked.resource) ||
      (asked.memory != kHostMemory) || asked.entries || !asked.size || (asked.size % kPage) ||
      (asked.size > Aperture::kSize) || (!asked.blob && (asked.size > kMostResponses))) {
    answer(request, kInvalidParameter);
    return;
  }
  auto made = std::make_shared<Resource>();
  made->id = asked.resource;
  made->owner = owner;
  made->size = asked.size;
  made->responses = !asked.blob;
  resources_[made->id] = made;
  ++owner->resources;
  request.resource = made;
  give(owner, std::move(request));
}

std::shared_ptr<Gpu::Context> Gpu::context(uint32_t id) const {
  auto found = contexts_.find(id);
  return (found == contexts_.end()) ? nullptr : found->second;
}

std::shared_ptr<Gpu::Resource> Gpu::resource(uint32_t id) const {
  auto found = resources_.find(id);
  return (found == resources_.end()) ? nullptr : found->second;
}

void Gpu::share(uint32_t number, std::function<void(base::Channel)> found) {
  Request request;
  request.resource = resource(number);
  if (!request.resource) {
    found(base::Channel());
    return;
  }
  request.turn = turn_;
  request.found = std::move(found);
  auto owner = request.resource->owner;
  give(owner, std::move(request));
}

void Gpu::give(const std::shared_ptr<Context> &context, Request request) {
  context->requests.push_back(std::move(request));
  context->wake.notify_one();
}

void Gpu::answer(Request &request, uint32_t type, const void *body, size_t size) {
  if (request.turn != turn_) {
    return;
  }
  auto header = request.header;
  header.type = type;
  header.flags &= kFenced | kRing;
  auto written = request.chain.write(0, &header, sizeof(header));
  if (size) {
    written += request.chain.write(sizeof(header), body, size);
  }
  if (!request.place) {
    finish(request.chain.head, static_cast<uint32_t>(written));
    return;
  }
  auto place = std::find_if(places_.begin(), places_.end(),
                            [&request](const Place &each) { return each.number == request.place; });
  if (place != places_.end()) {
    *place = {request.place, true, request.chain.head, static_cast<uint32_t>(written)};
  }
  while (!places_.empty() && places_.front().done) {
    finish(places_.front().head, places_.front().written);
    places_.pop_front();
  }
}

void Gpu::finish(uint16_t head, uint32_t written) {
  auto &requests = queue(kControlQueue);
  requests.give(memory_, head, written);
  if (requests.interrupts(memory_)) {
    used();
  }
}

void Gpu::reset() {
  ++turn_;
  for (const auto &context : serving_) {
    for (const auto &request : context->requests) {
      if (request.found) {
        request.found(base::Channel());
      }
    }
    context->requests.clear();
    context->fences.clear();
    context->resources = 0;
    context->ended = true;
    context->responsesResource.reset();
    context->wake.notify_all();
    context->fenced.notify_all();
  }
  contexts_.clear();
  resources_.clear();
  places_.clear();
  aperture_.clear(turn_);
  made_.notify_all();
}

bool Gpu::over(const Context &context) {
  return context.ended && !context.resources && context.requests.empty() && context.fences.empty();
}

void Gpu::start(const std::shared_ptr<Context> &context) {
  serving_.push_back(context);
  std::thread([this, context] { serve(context); }).detach();
}

void Gpu::serve(const std::shared_ptr<Context> &shared) {
  auto &context = *shared;
  Held held(lock_);
  for (;;) {
    context.waiting = true;
    settled_.notify_all();
    context.wake.wait(held, [&context] { return !context.requests.empty() || over(context); });
    context.waiting = false;
    if (context.requests.empty()) {
      break;
    }
    auto request = std::move(context.requests.front());
    context.requests.pop_front();
    if (request.found) {
      share(held, request);
      continue;
    }
    switch (request.header.type) {
    case kContextCreate:
      open(held, context, request);
      break;
    case kContextDestroy:
      context.attached.clear();
      answer(request, kOk);
      break;
    case kContextAttach:
      attach(held, context, request);
      break;
    case kContextDetach:
      detach(held, context, request);
      break;
    case kSubmit:
      submit(held, shared, request);
      break;
    case kResourceCreateBlob:
      make(held, context, request);
      break;
    case kResourceMapBlob:
      map(held, context, request);
      break;
    case kResourceUnmapBlob:
      unmap(held, *request.resource, request);
      answer(request, kOk);
      break;
    case kResourceUnref:
      release(held, context, request);
      break;
    }
  }
  std::erase(serving_, shared);
  context.fenced.notify_all();
  settled_.notify_all();
  held.unlock();
  // The driver lets the context go, with all it made, as its channels close.
  context.attached.clear();
  context.transport.reset();
}

void Gpu::open(Held &held, Context &context, Request &request) {
  held.unlock();
  base::Channel channel;
  base::Pageset pages;
  base::Vmar mapping;
  const desktop_gpu_progress *progress = nullptr;
  if (host_->createContext(context.name, channel, pages)) {
    try {
      mapping = base::Vmar::reserve(kCurrentAddressSpace, kPage);
      progress = reinterpret_cast<const desktop_gpu_progress *>(mapping.map(
          pages, kPage, MemoryPermissions::kRead, MemoryCache::kWriteBack, 0, mapping.start()));
    } catch (const std::exception &thrown) {
      base::logWarning("The GPU's progress could not be mapped: %s.", thrown.what());
    }
  }
  held.lock();
  if (!progress) {
    context.lost = true;
    answer(request, kFailed);
    return;
  }
  context.transport =
      std::make_shared<base::rpc::Client>(std::move(channel), rpc::GpuContext::kInterfaceId);
  context.progressPages = std::move(pages);
  context.progressMapping = std::move(mapping);
  context.progress = progress;
  answer(request, kOk);
}

void Gpu::make(Held &held, Context &context, Request &request) {
  auto &resource = *request.resource;
  BlobRequest asked;
  std::shared_ptr<base::rpc::Client> transport;
  base::Pageset pages;
  uint32_t answersAt = 0;
  if (!context.lost && body(request.chain, asked)) {
    held.unlock();
    auto creation = rpc::GpuContext::Client(*context.transport).createBlobRequest();
    creation.setMemory(kHostMemory);
    creation.setFlags(asked.flags & kMappable);
    creation.setBlobId(asked.blob);
    creation.setSize(resource.size);
    // Linux's own number for it, which the program's commands name it by.
    creation.setCommandId(resource.responses ? 0 : resource.id);
    auto made = creation.send().wait();
    if (made.ok()) {
      transport = std::make_shared<base::rpc::Client>(made.handles.resource.take(),
                                                      rpc::GpuResource::kInterfaceId);
      if (resource.responses) {
        auto cache = MemoryCache::kWriteBack;
        if (pagesOf(*transport, pages, cache)) {
          memcpy(&answersAt, copied(pages, kPage).data() + kAnswersStartAt, sizeof(answersAt));
        }
      }
    }
    held.lock();
  }
  if (request.turn != turn_) {
    return;
  }
  resource.transport = std::move(transport);
  resource.made = true;
  made_.notify_all();
  if (!resource.transport) {
    store(context, kErrorsAt, 1);
    answer(request, kFailed);
    return;
  }
  if (pages.valid()) {
    context.responses = std::move(pages);
    context.responsesSize = resource.size;
    context.answersAt = answersAt;
    context.responsesResource = request.resource;
  }
  answer(request, kOk);
}

void Gpu::map(Held &held, Context &context, Request &request) {
  auto &resource = *request.resource;
  MapRequest asked;
  auto shown = SystemCallError::kNotFound;
  auto cache = MemoryCache::kWriteBack;
  if (!body(request.chain, asked)) {
    shown = SystemCallError::kInvalid;
  } else if (context.responses.valid() && (context.responsesResource == request.resource)) {
    shown =
        aperture_.map(request.turn, asked.offset, resource.size, context.responses.handle(), cache);
  } else if (resource.transport && !context.lost) {
    held.unlock();
    base::Pageset pages;
    if (pagesOf(*resource.transport, pages, cache)) {
      shown = aperture_.map(request.turn, asked.offset, resource.size, pages.handle(), cache);
    }
    held.lock();
  }
  if (request.turn != turn_) {
    return;
  }
  if (shown != SystemCallError::kSuccess) {
    base::logWarning("Linux's %s could not map %llu KB of the GPU's memory (%d).",
                     context.name.c_str(), static_cast<unsigned long long>(resource.size >> 10),
                     static_cast<int>(shown));
    answer(request, kFailed);
    return;
  }
  resource.offset = asked.offset;
  MapInfo info = {(cache == MemoryCache::kWriteBack)        ? kMapCached
                  : (cache == MemoryCache::kWriteCombining) ? kMapWriteCombining
                                                            : kMapUncached,
                  0};
  answer(request, kOkMapInfo, &info, sizeof(info));
}

void Gpu::unmap(Held &held, Resource &resource, const Request &request) {
  auto offset = std::exchange(resource.offset, kNowhere);
  if (offset == kNowhere) {
    return;
  }
  held.unlock();
  aperture_.unmap(request.turn, offset, resource.size);
  held.lock();
}

void Gpu::release(Held &held, Context &context, Request &request) {
  auto &resource = *request.resource;
  unmap(held, resource, request);
  if (request.turn != turn_) {
    return;
  }
  if (context.responsesResource == request.resource) {
    context.responsesResource.reset();
    context.responses = {};
    context.responsesSize = 0;
  }
  // The driver lets it go once the last channel to it closes: this one, or one another context is
  // still being given it by.
  resource.transport.reset();
  --context.resources;
  answer(request, kOk);
}

void Gpu::attach(Held &held, Context &context, Request &request) {
  const auto &resource = request.resource;
  // Linux gives a context the buffers it made itself too.
  if ((resource->owner.get() == &context) || context.lost) {
    answer(request, kOk);
    return;
  }
  auto found = context.attached.find(resource->id);
  if (found != context.attached.end()) {
    ++found->second.count;
    answer(request, kOk);
    return;
  }
  // Made by a request before this one, which another thread may still be carrying out.
  made_.wait(held, [&] { return resource->made || (request.turn != turn_); });
  if (request.turn != turn_) {
    return;
  }
  auto source = resource->transport;
  base::Channel channel;
  if (source) {
    held.unlock();
    auto shared = rpc::GpuResource::Client(*source).shareRequest().send().wait();
    if (shared.ok()) {
      auto attachment = rpc::GpuContext::Client(*context.transport).attachRequest();
      attachment.handles.resource = shared.handles.resource.take();
      attachment.setCommandId(resource->id);
      auto attached = attachment.send().wait();
      if (attached.ok()) {
        channel = attached.handles.resource.take();
      }
    }
    held.lock();
    if (request.turn != turn_) {
      return;
    }
  }
  if (!channel.valid()) {
    store(context, kErrorsAt, 1);
    answer(request, kFailed);
    return;
  }
  context.attached[resource->id] = {std::move(channel), 1};
  answer(request, kOk);
}

void Gpu::share(Held &held, Request &request) {
  auto source = request.resource->transport;
  base::Channel channel;
  if (source) {
    held.unlock();
    auto shared = rpc::GpuResource::Client(*source).shareRequest().send().wait();
    if (shared.ok()) {
      channel = shared.handles.resource.take();
    }
    held.lock();
  }
  request.found(std::move(channel));
}

void Gpu::detach(Held &held, Context &context, Request &request) {
  // A context keeps what it made until Linux lets the buffer go, but for its response memory. The
  // program may ask for that again once it has closed it, as one that opens its GPU's library a
  // second time does, and Linux lets the buffer go some time after asking for the next. The driver
  // makes it again only once it knows this one is gone.
  if (context.responsesResource == request.resource) {
    context.responsesResource.reset();
    context.responses = {};
    context.responsesSize = 0;
    if (auto transport = request.resource->transport) {
      held.unlock();
      (void)rpc::GpuResource::Client(*transport).destroyRequest().send().wait();
      held.lock();
      if (request.turn != turn_) {
        return;
      }
    }
  }
  auto found = context.attached.find(request.resource->id);
  if ((found != context.attached.end()) && !--found->second.count) {
    context.attached.erase(found);
  }
  answer(request, kOk);
}

void Gpu::submit(Held &held, const std::shared_ptr<Context> &shared, Request &request) {
  auto &context = *shared;
  auto &header = request.header;
  uint32_t timeline = (header.flags & kRing) ? header.ring : 0;
  SubmitRequest asked = {};
  auto given = request.chain.readableSize();
  auto fits = body(request.chain, asked) && asked.size && (asked.size <= given - kCommandsAt) &&
              (asked.size <= base::rpc::kMaxMessageSize) && (timeline < DESKTOP_GPU_MAX_TIMELINES);
  timeline = fits ? timeline : 0;
  submitted_ = true;

  auto done = false;
  if (fits && !context.lost) {
    held.unlock();
    auto submission = rpc::GpuContext::Client(*context.transport).submitRequest();
    auto commands = submission.initCommand(asked.size);
    request.chain.read(kCommandsAt, commands.begin(), asked.size);
    submission.setTimeline(static_cast<uint8_t>(timeline));
    auto submitted = submission.send().wait();
    done = submitted.ok();
    auto gone = !done && base::connectionLost(*context.transport);
    held.lock();
    if (request.turn != turn_) {
      return;
    }
    if (done) {
      context.last[timeline] = static_cast<uint32_t>(submitted.results().getCompletion());
    } else if (gone) {
      lose(context);
    }
  }
  if (!done) {
    refuse(context, request);
  }

  auto type = done ? kOk : kFailed;
  if (!(header.flags & kFenced)) {
    answer(request, type);
    return;
  }
  // One that failed is answered after those before it on its timeline, since Linux takes a fence
  // as following them.
  context.fences.push_back({std::move(request), type, timeline, context.last[timeline]});
  complete(context);
  if (context.fences.empty()) {
    return;
  }
  if (context.watched) {
    context.fenced.notify_one();
    return;
  }
  context.watched = true;
  std::thread([this, shared] { watch(shared); }).detach();
}

void Gpu::complete(Context &context) {
  auto &fences = context.fences;
  for (auto fence = fences.begin(); fence != fences.end();) {
    if (context.lost || !context.progress ||
        reached(*context.progress, fence->timeline, fence->sequence)) {
      answer(fence->request, fence->answer);
      fence = fences.erase(fence);
    } else {
      ++fence;
    }
  }
  if (fences.empty()) {
    settled_.notify_all();
    context.wake.notify_one();
  }
}

void Gpu::watch(const std::shared_ptr<Context> &shared) {
  auto &context = *shared;
  Held held(lock_);
  while (!over(context)) {
    if (context.fences.empty()) {
      context.fenced.wait(held);
      continue;
    }
    // Read first, so that whatever completes after the fences are looked at ends the wait.
    auto generation = __atomic_load_n(&context.progress->generation, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&context.progress->lost, __ATOMIC_ACQUIRE)) {
      lose(context);
    }
    complete(context);
    if (context.fences.empty()) {
      continue;
    }
    auto transport = context.transport;
    held.unlock();
    auto *word = const_cast<int *>(reinterpret_cast<const int *>(&context.progress->generation));
    auto waited =
        base::futexWait(word, static_cast<int>(generation),
                        base::systemDeadline(base::deadlineAfter(kWatchSlice)), kNoFutexOwner);
    auto gone = (waited == SystemCallError::kTimedOut) && base::connectionLost(*transport);
    held.lock();
    if (gone) {
      lose(context);
    }
  }
}

void Gpu::lose(Context &context) {
  if (context.lost) {
    return;
  }
  context.lost = true;
  base::logWarning("Linux's %s lost the GPU.", context.name.c_str());
  store(context, kErrorsAt, 1);
}

void Gpu::refuse(Context &context, const Request &request) {
  if (!context.responses.valid()) {
    return;
  }
  SubmitRequest asked;
  if (!body(request.chain, asked)) {
    return;
  }
  auto end = std::min<size_t>(request.chain.readableSize(), kCommandsAt + size_t{asked.size});
  Command command;
  auto number = std::optional<uint32_t>();
  for (auto at = kCommandsAt; end - at >= sizeof(command); at += command.length) {
    request.chain.read(at, &command, sizeof(command));
    if ((command.length < sizeof(command)) || (command.length > end - at)) {
      break;
    }
    // A command with no answer names the start of the answers, where another's may be.
    if (command.answer) {
      store(context, uint64_t{context.answersAt} + command.answer + kResultAt, kLostResult);
    }
    number = command.number;
  }
  store(context, kErrorsAt, 1);
  if (number) {
    store(context, kNumberAt, *number);
  }
}

void Gpu::store(Context &context, uint64_t offset, uint32_t value) {
  if (!context.responses.valid() || (offset + sizeof(value) > context.responsesSize)) {
    return;
  }
  auto write = [&] {
    auto size = sizeof(value);
    return base::pagesetWrite(context.responses.handle(), static_cast<size_t>(offset), &value,
                              &size) == SystemCallError::kSuccess;
  };
  if (!write() && replaceResponses(context, std::string())) {
    (void)write();
  }
}

bool Gpu::replaceResponses(Context &context, const std::string &contents) {
  try {
    auto size = static_cast<size_t>(context.responsesSize);
    auto pages = base::PagesetRef::create(size);
    pages.alloc(0, size);
    context.responses = std::move(pages);
  } catch (const std::exception &thrown) {
    base::logWarning("Linux's %s could not be told it lost the GPU: %s.", context.name.c_str(),
                     thrown.what());
    return false;
  }
  if (contents.empty()) {
    auto size = sizeof(context.answersAt);
    (void)base::pagesetWrite(context.responses.handle(), kAnswersStartAt, &context.answersAt,
                             &size);
  } else {
    auto size = contents.size();
    (void)base::pagesetWrite(context.responses.handle(), 0, contents.data(), &size);
  }
  uint32_t errors = 1;
  auto size = sizeof(errors);
  (void)base::pagesetWrite(context.responses.handle(), kErrorsAt, &errors, &size);

  const auto &resource = context.responsesResource;
  if (resource && (resource->offset != kNowhere)) {
    (void)aperture_.map(turn_, resource->offset, resource->size, context.responses.handle(),
                        MemoryCache::kWriteBack);
  }
  return true;
}

bool Gpu::settle(Held &held) {
  auto idle = [this] {
    return std::all_of(serving_.begin(), serving_.end(), [](const auto &context) {
      return context->waiting && context->requests.empty() && context->fences.empty();
    });
  };
  if (!settled_.wait_for(held, kSettleWait, idle)) {
    base::logWarning("The GPU is still busy with Linux's work.");
    return false;
  }
  return true;
}

bool Gpu::save(Saved &saved) {
  Device::save(saved);
  saved.put(static_cast<uint32_t>(serving_.size()));
  for (const auto &context : serving_) {
    saved.put(context->id).put(context->ended).text(context->name);
    auto size = context->responses.valid() ? context->responsesSize : 0;
    saved.put(size).put(context->answersAt);
    if (size) {
      saved.text(copied(context->responses, static_cast<size_t>(size)));
    }
  }
  saved.put(static_cast<uint32_t>(resources_.size()));
  for (const auto &[id, resource] : resources_) {
    auto owner = std::find(serving_.begin(), serving_.end(), resource->owner);
    saved.put(id).put(static_cast<uint32_t>(owner - serving_.begin()));
    saved.put(resource->size).put(resource->responses).put(resource->offset);
  }
  return true;
}

bool Gpu::load(Loaded &loaded) {
  uint32_t count = 0;
  if (!Device::load(loaded) || !loaded.get(count) || (count > kMostContexts)) {
    return false;
  }
  std::vector<std::shared_ptr<Context>> contexts;
  std::vector<std::string> contents(count);
  for (uint32_t index = 0; index < count; ++index) {
    auto context = std::make_shared<Context>();
    context->lost = true;
    if (!loaded.get(context->id) || !loaded.get(context->ended) || !loaded.text(context->name) ||
        !loaded.get(context->responsesSize) || !loaded.get(context->answersAt) ||
        (context->responsesSize > kMostResponses) ||
        (context->responsesSize &&
         (!loaded.text(contents[index]) || (contents[index].size() != context->responsesSize)))) {
      return false;
    }
    contexts.push_back(std::move(context));
  }
  if (!loaded.get(count)) {
    return false;
  }
  for (uint32_t index = 0; index < count; ++index) {
    auto resource = std::make_shared<Resource>();
    uint32_t owner = 0;
    if (!loaded.get(resource->id) || !loaded.get(owner) || (owner >= contexts.size()) ||
        !loaded.get(resource->size) || !loaded.get(resource->responses) ||
        !loaded.get(resource->offset)) {
      return false;
    }
    resource->made = true;
    resource->owner = contexts[owner];
    ++resource->owner->resources;
    if (resource->responses && resource->owner->responsesSize) {
      resource->owner->responsesResource = resource;
    }
    resources_[resource->id] = std::move(resource);
  }
  for (size_t index = 0; index < contexts.size(); ++index) {
    auto &context = contexts[index];
    if (context->responsesSize && !replaceResponses(*context, contents[index])) {
      return false;
    }
    if (!context->ended) {
      contexts_[context->id] = context;
    }
    start(context);
  }
  return true;
}
} // namespace virtio
} // namespace desktop::vms::worker
