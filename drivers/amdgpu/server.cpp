/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU service
 *   Desktop Drivers
 **********************************************************/
#include "server.h"

#include "display.h"

#include <algorithm>
#include <base/channel.h>
#include <base/commandline.h>
#include <base/log.h>
#include <base/process.h>
#include <drm-uapi/drm_fourcc.h>
#include <exception>
#include <gpu.capnp.h>

namespace desktop::amdgpu {
namespace {

// Blob sizes and the CPU's view of them are in pages.
constexpr uint32_t kBlobAlignment = 4096;

// Presentation formats, as virtio-gpu numbers them (<gpu/native.h>). Both have the byte order of
// the display engine's 32-bit ARGB, the format firmware's surface uses, which the pipe keeps.
constexpr uint32_t kFormatB8G8R8A8 = 1;
constexpr uint32_t kFormatB8G8R8X8 = 2;
// And <gpu/native.h>'s 10-bit format, which virtio-gpu has no number for, the pipe's ARGB2101010.
constexpr uint32_t kFormatA2R10G10B10 = 0x100;

// Where a presented surface may start within its buffer. The display engine's own requirement is
// not established; 256 bytes is a conservative choice, and the buffers in the laptop's Linux trace
// were aligned far more.
constexpr uint64_t kSurfaceAlignment = 256;

// displaydcc=0 on the boot line: the display neither offers nor accepts the compressed layout, so
// every surface it scans out is tiled or linear. See README.md#compressed-surfaces.
bool compressedScanout() {
  static const bool allowed = base::commandLineOption("displaydcc") != "0";
  return allowed;
}

// A token's fields: the context in the top 24 bits, the timeline in the next 8, the sequence in the
// low 32.
uint64_t token(uint32_t context, uint32_t timeline, uint32_t sequence) {
  return (uint64_t{context & 0xffffff} << 40) | (uint64_t{timeline} << 32) | sequence;
}
} // namespace

class ResourceService;

// One client's GpuContext: its NativeContext, and the resources made through it. Commands run one
// submission at a time, in the order they arrive, so a later call from the client sees an earlier
// one's effects.
class ContextService : public rpc::GpuContext::Service {
public:
  // Both defined after ResourceService, which their members need whole.
  ContextService(NativeServer &server, uint32_t id, uint32_t timelines, bool presents,
                 Client client, std::unique_ptr<NativeContext> native);
  ~ContextService() override;

  base::rpc::Handled createBlob(CreateBlobContext context) override;
  base::rpc::Handled submit(SubmitContext context) override;
  base::rpc::Handled attach(AttachContext context) override;
  base::rpc::Handled destroy(DestroyContext context) override {
    co_await close();
    context.reply();
  }

  void scheduleClose() {
    if (!closing_ && native_) {
      server_.device_.executor.spawn(closeDetached());
    }
  }

  // Always true.
  base::Async<bool> close();

  NativeContext *native() { return native_.get(); }
  const NativeContext *native() const { return native_.get(); }

  // Who made the context.
  const Client &client() const { return client_; }

  // What shows the display's output `output` while it is lit, which the context's buffers can be
  // presented to.
  Presenter *presenter(uint32_t output) {
    return server_.device_.display ? server_.device_.display->presenterFor(output) : nullptr;
  }
  Device &device() { return server_.device_; }

  const DeviceInfo &info() const { return server_.device_.info; }

  base::Executor &executor() { return server_.device_.executor; }

  // Whether nothing can reach this service any more, so it may be destroyed.
  bool reclaimable() const;

  // The resource served on the channel whose object ID is `channel`, or null.
  ResourceService *serving(uint64_t channel);

private:
  friend class ResourceService;

  base::Task closeDetached() { co_await close(); }

  struct Entry {
    std::unique_ptr<ResourceService> service;
  };

  NativeServer &server_;
  uint32_t id_;
  uint32_t timelines_;
  // Whether createBlob's resources may be presented.
  bool presents_;
  Client client_;
  std::unique_ptr<NativeContext> native_;
  base::AsyncMutex lock_{server_.device_.executor};
  std::vector<Entry> resources_;
  bool closing_ = false;
};

// One blob: the response memory (blob ID 0) or a buffer GEM_NEW made, served on each channel it has
// been given on: the one createBlob answered with, and any share or adopt made since. It is
// released when the last closes, or at once by destroy. Each channel may present or not, as the
// connection it was made or adopted through could; a share is like the channel it came from.
class ResourceService : public rpc::GpuResource::Service {
public:
  ResourceService(ContextService &owner, NativeContext::Object *object, uint64_t blobId,
                  uint64_t size, uint32_t flags)
      : owner_(owner), object_(object), blobId_(blobId), size_(size), flags_(flags) {}

  // Serves the resource on another channel, which may present if `presents`.
  void serve(base::Channel channel, bool presents) {
    auto id = channel.id();
    auto server =
        std::make_unique<rpc::GpuResource::Server>(owner_.executor(), std::move(channel), *this);
    server->onEnded(
        [](void *opaque) {
          auto &service = *static_cast<ResourceService *>(opaque);
          if (!--service.channels_) {
            service.close();
          }
        },
        this);
    server->start();
    ++channels_;
    servers_.push_back({std::move(server), id, presents});
  }

  ContextService &owner() { return owner_; }

  // The buffer, or null for the response memory.
  NativeContext::Object *object() { return object_; }

  // Whether this resource is served on the channel whose object ID is `channel`, and can still be
  // served on another.
  bool serves(uint64_t channel) const {
    return !closed_ && owner_.native() &&
           std::any_of(servers_.begin(), servers_.end(), [channel](const auto &served) {
             return (served.channel == channel) && !served.server->finished();
           });
  }

  // Stops serving every channel, as when the context closes.
  void stop() {
    for (auto &served : servers_) {
      served.server->stop();
    }
  }

  // Whether every channel has ended and no call on one is still being answered: present waits for
  // the display, using this service, after its caller may have gone.
  bool finished() const {
    return std::all_of(servers_.begin(), servers_.end(), [](const auto &served) {
      return served.server->finished() && served.server->idle();
    });
  }

  base::rpc::Handled share(ShareContext context) override {
    if (closed_ || !owner_.native()) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    auto presents = presentsFor(context.replyTarget());
    auto pair = base::Channel::create();
    serve(std::move(pair.first), presents);
    context.handles.resource = std::move(pair.second);
    context.reply();
  }

  base::rpc::Handled info(InfoContext context) override {
    if (closed_ || !owner_.native()) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    context.results().setSize(size_);
    context.results().setBlobId(blobId_);
    context.results().setFlags(flags_);
    context.results().setCommandId(object_ ? object_->resourceId : 0);
    context.reply();
  }

  base::rpc::Handled map(MapContext context) override {
    auto *native = owner_.native();
    if (closed_ || !native) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (!(flags_ & VIRTGPU_BLOB_FLAG_USE_MAPPABLE)) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    auto cache = MemoryCache::kWriteBack;
    const auto *pages = object_ ? native->view(*object_, cache) : native->responsePages();
    if (!pages) {
      context.fail(SystemCallError::kNoMemory);
      co_return;
    }
    try {
      auto shared =
          pages->duplicate(PagesetRights::kDuplicate | PagesetRights::kTransfer |
                           PagesetRights::kObserve | PagesetRights::kRead | PagesetRights::kWrite);
      context.handles.pages = std::move(shared);
      context.results().setCache(static_cast<uint32_t>(cache));
      context.reply();
    } catch (const std::exception &) {
      context.fail(SystemCallError::kNoMemory);
    }
  }

  // The client's mappings stay valid until the resource is destroyed, which revokes them.
  base::rpc::Handled unmap(UnmapContext context) override {
    if (closed_ || !owner_.native()) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    context.reply();
  }

  // Flips an output's pipe to this buffer; see The display engine in the README. It must be frame
  // buffer memory holding the output's mode: its size and 32-bit pixels, either linear with the
  // pipe's pitch from an offset the display engine can start at, or in one of the layouts
  // TiledFormat names, whole 64 KB blocks from a block boundary. A compressed one's metadata is in
  // the same memory, from a block boundary, with the pitch a surface of the mode's width has. The
  // completion is on kPresentTimeline, and is reached when the buffer is on the screen.
  base::rpc::Handled present(PresentContext context) override {
    auto *native = owner_.native();
    auto request = context.params();
    auto *presenter = owner_.presenter(request.getOutput());
    if (closed_ || !native) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (!presentsFor(context.replyTarget())) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto format = request.getFormat();
    auto offset = uint64_t{request.getOffset()};
    if (!object_ || (object_->buffer->heap() != Buffer::Heap::kVram) ||
        (owner_.timelines_ <= kPresentTimeline)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    if (!presenter) {
      auto *display = owner_.device().display;
      context.fail((display && display->has(request.getOutput())) ? SystemCallError::kNotReady
                                                                  : SystemCallError::kInvalid);
      co_return;
    }
    const auto &mode = presenter->mode();
    auto stride = request.getStride();
    auto modifier = request.getModifier();
    auto metaOffset = uint64_t{request.getMetaOffset()};
    auto metaPitch = request.getMetaPitch();
    const auto &facts = owner_.info().facts();
    TiledFormat tiled(facts.gbAddrConfig, facts.externalRevision);
    auto compressed = compressedScanout() && (modifier == tiled.compressedModifier);
    auto gpu = object_->buffer->gpu();
    auto size = object_->buffer->size();
    auto layout = presenter->linear();
    auto alignment = kSurfaceAlignment;
    auto bytes = uint64_t{mode.bytes()};
    auto sized = stride == mode.pitch * 4;
    if ((modifier == tiled.modifier) || compressed) {
      auto pitch = stride / 4;
      auto rows = (uint64_t{mode.height} + TiledFormat::kBlockPixels - 1) /
                  TiledFormat::kBlockPixels * TiledFormat::kBlockPixels;
      layout = compressed ? presenter->compressed(tiled, pitch, metaPitch)
                          : presenter->tiled(tiled, pitch);
      alignment = TiledFormat::kBlockBytes;
      bytes = uint64_t{stride} * rows;
      sized = !(stride % 4) && (pitch >= mode.width) && (pitch <= kSurfacePitchMask + 1) &&
              !(pitch % TiledFormat::kBlockPixels);
    } else if (modifier != DRM_FORMAT_MOD_LINEAR) {
      sized = false;
    }
    // The metadata the display reads, which only a compressed layout has: in this memory, from a
    // block boundary, its pitch the one the deadlines were worked out for, and all of it inside.
    if (compressed) {
      sized = sized && (metaPitch == TiledFormat::metaPitch(mode.width)) &&
              !((gpu + metaOffset) % TiledFormat::kBlockBytes) && (metaOffset <= size) &&
              (TiledFormat::metaBytes(metaPitch, mode.height) <= size - metaOffset);
    } else if (metaOffset || metaPitch) {
      sized = false;
    }
    if (!sized || (request.getWidth() != mode.width) || (request.getHeight() != mode.height) ||
        ((format != kFormatB8G8R8A8) && (format != kFormatB8G8R8X8) &&
         (format != kFormatA2R10G10B10)) ||
        ((gpu + offset) % alignment) || (offset > size) || (bytes > size - offset)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    if (presenter->blanked()) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }

    // With `wait`, the answer waits for the flip too. The state is shared with the flip's
    // completion, which may outlive this call's frame only if the call is abandoned.
    struct Shown {
      explicit Shown(base::Executor &executor) : waiters(executor) {}
      bool done = false;
      base::Waiters waiters;
    };
    auto wait = request.getWait();
    auto shown = std::make_shared<Shown>(owner_.executor());
    auto &vm = native->vm();
    auto sequence = vm.nextSequence(kPresentTimeline);
    layout.format =
        format == kFormatA2R10G10B10 ? kSurfaceFormatArgb2101010 : kSurfaceFormatArgb8888;
    Presenter::Surface surface{gpu + offset, compressed ? gpu + metaOffset : 0, layout};
    auto flipped = co_await presenter->show(surface, &vm, [&vm, sequence, shown] {
      vm.complete(kPresentTimeline, sequence);
      shown->done = true;
      shown->waiters.notify();
    });
    // The output was put out meanwhile.
    if (!flipped) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    while (wait && !shown->done) {
      co_await shown->waiters;
    }
    context.results().setCompletion(token(owner_.id_, kPresentTimeline, sequence));
    context.results().setTimeline(kPresentTimeline);
    context.reply();
  }

  base::rpc::Handled destroy(DestroyContext context) override {
    co_await owner_.device().untilAwake();
    close();
    context.reply();
  }

  // Frees the buffer once the GPU is done with it. The response memory lives as long as the
  // context.
  void close() {
    if (closed_) {
      return;
    }
    closed_ = true;
    if (object_ && owner_.native()) {
      owner_.native()->release(object_->resourceId);
    }
    object_ = nullptr;
  }

private:
  struct Served {
    std::unique_ptr<rpc::GpuResource::Server> server;
    // The object ID of the end served, which Gpu.adopt finds the resource by.
    uint64_t channel;
    bool presents;
  };

  // Whether the channel a call arrived on may present.
  bool presentsFor(const base::rpc::ReplyTarget &target) const {
    return std::any_of(servers_.begin(), servers_.end(), [&target](const auto &served) {
      return (&served.server->transport() == target.server) && served.presents;
    });
  }

  ContextService &owner_;
  NativeContext::Object *object_;
  uint64_t blobId_;
  uint64_t size_;
  uint32_t flags_;
  bool closed_ = false;
  unsigned channels_ = 0;
  std::vector<Served> servers_;
};

ContextService::ContextService(NativeServer &server, uint32_t id, uint32_t timelines, bool presents,
                               Client client, std::unique_ptr<NativeContext> native)
    : server_(server), id_(id), timelines_(timelines), presents_(presents),
      client_(std::move(client)), native_(std::move(native)) {}

ContextService::~ContextService() = default;

base::rpc::Handled ContextService::createBlob(CreateBlobContext context) {
  auto memory = context.params().getMemory();
  auto flags = context.params().getFlags();
  auto blobId = context.params().getBlobId();
  auto size = context.params().getSize();
  if (closing_ || !native_) {
    context.fail(SystemCallError::kCanceled);
    co_return;
  }
  // Nothing is shared with another device or process, so only mappability is offered.
  if ((memory != VIRTGPU_BLOB_MEM_HOST3D) || (flags & ~uint32_t{VIRTGPU_BLOB_FLAG_USE_MAPPABLE}) ||
      !size || (size % kBlobAlignment) || (!blobId && !(flags & VIRTGPU_BLOB_FLAG_USE_MAPPABLE))) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }

  auto held = co_await lock_.lock();
  if (closing_ || !native_) {
    context.fail(SystemCallError::kCanceled);
    co_return;
  }
  NativeContext::Object *object = nullptr;
  if (!blobId) {
    if (!native_->createResponses(size)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
  } else if (!(object = native_->claim(blobId, size))) {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }

  auto pair = base::Channel::create();
  auto service = std::make_unique<ResourceService>(*this, object, blobId, size, flags);
  service->serve(std::move(pair.first), presents_);
  resources_.push_back({std::move(service)});
  context.handles.resource = std::move(pair.second);
  context.reply();
}

// The given channel is found as Gpu.adopt finds one. The new resource is this context's, as if it
// had made it, so its command ID names it here.
base::rpc::Handled ContextService::attach(AttachContext context) {
  auto given = context.paramHandles.resource.take();
  uint64_t peer = 0;
  try {
    peer = given.valid() ? given.peerId() : 0;
  } catch (const std::exception &) {
  }
  if (closing_ || !native_) {
    context.fail(SystemCallError::kCanceled);
    co_return;
  }

  // Found with the lock held, and attached without suspending, so the owner cannot release the
  // buffer in between.
  co_await device().untilAwake();
  auto held = co_await lock_.lock();
  if (closing_ || !native_) {
    context.fail(SystemCallError::kCanceled);
    co_return;
  }
  auto *resource = peer ? server_.serving(peer) : nullptr;
  auto *foreign = resource ? resource->object() : nullptr;
  auto *owner = resource ? resource->owner().native() : nullptr;
  if (!foreign || !owner) {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }
  auto *object = native_->attach(*owner, *foreign);
  if (!object) {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }

  auto pair = base::Channel::create();
  auto service = std::make_unique<ResourceService>(*this, object, 0, object->buffer->size(), 0);
  service->serve(std::move(pair.first), presents_);
  resources_.push_back({std::move(service)});
  context.handles.resource = std::move(pair.second);
  context.reply();
}

base::rpc::Handled ContextService::submit(SubmitContext context) {
  auto timeline = context.params().getTimeline();
  auto command = context.params().getCommand();
  if (closing_ || !native_) {
    context.fail(SystemCallError::kCanceled);
    co_return;
  }
  if ((timeline >= timelines_) || !command.size()) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }
  for (auto dependency : context.params().getDependencies()) {
    auto on = static_cast<uint32_t>((dependency >> 32) & 0xff);
    auto sequence = static_cast<uint32_t>(dependency);
    if (((dependency >> 40) != id_) || (on >= timelines_) ||
        (static_cast<int32_t>(native_->progress().completed[on] - sequence) < 0)) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
  }

  // The command may be changed by the client while it runs, so it runs from a copy.
  std::vector<uint8_t> bytes(command.begin(), command.end());
  co_await device().untilAwake();
  auto held = co_await lock_.lock();
  if (closing_ || !native_) {
    context.fail(SystemCallError::kCanceled);
    co_return;
  }
  auto sequence = co_await native_->execute(bytes, timeline);
  if (!sequence) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }
  context.results().setCompletion(token(id_, timeline, *sequence));
  context.reply();
}

base::Async<bool> ContextService::close() {
  if (closing_ || !native_) {
    co_return true;
  }
  closing_ = true;
  co_await device().untilAwake();
  // Once any command under way has run.
  auto held = co_await lock_.lock();
  for (auto &resource : resources_) {
    resource.service->close();
    resource.service->stop();
  }
  co_await native_->close();
  native_.reset();
  co_return true;
}

ResourceService *ContextService::serving(uint64_t channel) {
  for (auto &resource : resources_) {
    if (resource.service->serves(channel)) {
      return resource.service.get();
    }
  }
  return nullptr;
}

bool ContextService::reclaimable() const {
  if (native_ || closing_ == false) {
    return false;
  }
  return std::all_of(resources_.begin(), resources_.end(),
                     [](const auto &resource) { return resource.service->finished(); });
}

NativeServer::NativeServer(Device &device, std::string name)
    : device_(device), name_(std::move(name)), capset_(device.info.capset()) {}

NativeServer::~NativeServer() = default;

base::rpc::Handled NativeServer::capabilities(CapabilitiesContext context, bool display) {
  context.results().setDevice(name_);
  context.results().setProtocol(::GpuProtocol::AMDGPU_NATIVE);
  // virglrenderer's DRM capset has only version 0.
  context.results().setCapsetVersion(0);
  context.results().setCapset(capnp::Data::Reader(capset_.data(), capset_.size()));
  auto reserve = display ? 0 : device_.limits.vramReserve;
  auto heap = device_.heap.size();
  context.results().setApertureSize((heap > reserve) ? heap - reserve : 0);
  context.results().setBlobAlignment(kBlobAlignment);
  context.results().setMaxTimelines(kTimelines);
  // The compressed layout first, as Linux offers it: DCC is meant to save memory traffic in drawing
  // and in scanning out, which has not been measured here.
  if (device_.display) {
    const auto &facts = device_.info.facts();
    TiledFormat tiled(facts.gbAddrConfig, facts.externalRevision);
    if (compressedScanout()) {
      auto modifiers = context.results().initPresentModifiers(2);
      modifiers.set(0, tiled.compressedModifier);
      modifiers.set(1, tiled.modifier);
    } else {
      context.results().initPresentModifiers(1).set(0, tiled.modifier);
    }
  }
  context.reply();
  co_return;
}

base::rpc::Handled NativeServer::createContext(CreateContextContext context, bool presents,
                                               Client client) {
  auto timelines = context.params().getTimelines();
  auto name = context.params().getName();
  if (!timelines || (timelines > DESKTOP_GPU_MAX_TIMELINES) || (name.size() > 63)) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }
  // Required, and checked here rather than when the first buffer is charged, so a client that
  // cannot pay finds out from the call that set it up.
  base::Process payer(context.paramHandles.payer.take());
  if (!payer.valid() ||
      !hasRights(payer.info().rights.as<ProcessRights>(), ProcessRights::kCharge)) {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  co_await device_.untilAwake();
  if (device_.failed) {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

  // Contexts whose callers have gone. Submissions and blob creation wait on the GPU using their
  // service, so a server goes once idle too.
  std::erase_if(contexts_, [](const Entry &entry) {
    return entry.server->finished() && entry.server->idle() && entry.service->reclaimable();
  });

  const char *who = client.application.empty() ? "a client" : client.application.c_str();
  if (barred_.contains(client.application)) {
    base::logWarning("No GPU context for %s (%s): the GPU is not served to it any more.", who,
                     name.cStr());
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }
  if (!client.display) {
    auto held = static_cast<size_t>(
        std::count_if(contexts_.begin(), contexts_.end(), [&client](const Entry &entry) {
          return entry.service->native() && (entry.service->client().session == client.session);
        }));
    if (held >= kContextsPerClient) {
      base::logWarning("No GPU context for %s (%s): it holds %zu, the most a client may.", who,
                       name.cStr(), held);
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    if (device_.vmids.available() <= kVmidsKeptForDisplay) {
      base::logWarning("No GPU context for %s (%s): the VMIDs left are kept for the display's "
                       "clients.",
                       who, name.cStr());
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
  }

  const char *reason = nullptr;
  auto native = NativeContext::create(device_, client.display, std::move(payer), reason);
  if (!native) {
    base::logWarning("No GPU context for %s: %s.", name.cStr(), reason);
    context.fail(SystemCallError::kNotReady);
    co_return;
  }

  PagesetHandle progress;
  try {
    progress =
        native->vm()
            .progressPages()
            .duplicate(PagesetRights::kTransfer | PagesetRights::kRead | PagesetRights::kObserve)
            .release();
  } catch (const std::exception &) {
    context.fail(SystemCallError::kNoMemory);
    co_return;
  }

  native->vm().setOwner(client.application);
  base::logInfo("GPU context %u for %s in VMID %u, made by %s.", nextId_, name.cStr(),
                native->vm().vmid(), who);
  auto pair = base::Channel::create();
  auto service =
      std::make_unique<ContextService>(*this, nextId_++, std::min<uint32_t>(timelines, kTimelines),
                                       presents, std::move(client), std::move(native));
  auto server =
      std::make_unique<rpc::GpuContext::Server>(device_.executor, std::move(pair.first), *service);
  server->onEnded([](void *opaque) { static_cast<ContextService *>(opaque)->scheduleClose(); },
                  service.get());
  server->start();
  contexts_.push_back({std::move(service), std::move(server)});
  context.handles.context = std::move(pair.second);
  context.handles.progress = base::Pageset(progress);
  context.reply();
}

// The channel given leads to one of this server's resources if its far end is one a resource is
// served on. Any connection's resources are found, so a client can adopt through the display's
// connection what it drew through the gpu device's.
base::rpc::Handled NativeServer::adopt(AdoptContext context, bool presents) {
  auto given = context.paramHandles.resource.take();
  uint64_t peer = 0;
  try {
    peer = given.valid() ? given.peerId() : 0;
  } catch (const std::exception &) {
  }

  auto *resource = peer ? serving(peer) : nullptr;
  if (!resource) {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }

  // Served on the new channel before the given one closes, which would release the resource if
  // it were its last.
  auto pair = base::Channel::create();
  resource->serve(std::move(pair.first), presents);
  context.handles.resource = std::move(pair.second);
  context.reply();
}

ResourceService *NativeServer::serving(uint64_t channel) {
  for (auto &entry : contexts_) {
    if (auto *resource = entry.service->serving(channel)) {
      return resource;
    }
  }
  return nullptr;
}

base::rpc::Handled NativeServer::powerReport(PowerReportContext context) {
  auto report = powerReport_ ? powerReport_() : std::string();
  context.results().setReport(report.c_str());
  context.reply();
  co_return;
}

base::rpc::Handled NativeServer::powerSample(PowerSampleContext context) {
  if (!powerSample_) {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }
  powerSample_(context.results());
  context.reply();
  co_return;
}

void NativeServer::fault(uint32_t vmid, uint64_t address, uint32_t status, uint32_t hub) {
  for (auto &entry : contexts_) {
    auto *native = entry.service->native();
    if (native && (native->vm().vmid() == vmid)) {
      base::logError("GPU context in VMID %u faulted at GPU %llx on the %s (status %08x); it is "
                     "lost.",
                     vmid, static_cast<unsigned long long>(address),
                     (hub == kMmhubNumber) ? "MMHUB" : "GFXHUB", status);
      native->fault(address, status, hub);
    }
  }
}

void NativeServer::fail() {
  device_.failed = true;
  for (auto &entry : contexts_) {
    if (auto *native = entry.service->native()) {
      native->lose();
    }
  }
  release();
}

std::optional<Client> NativeServer::clientOf(const Context &vm) const {
  for (const auto &entry : contexts_) {
    const auto *native = entry.service->native();
    if (native && (&native->vm() == &vm)) {
      return entry.service->client();
    }
  }
  return std::nullopt;
}

void NativeServer::bar(const std::string &application, const char *why) {
  base::logError("Not serving %s the GPU any more: %s.", application.c_str(), why);
  barred_.insert(application);
  for (auto &entry : contexts_) {
    auto *native = entry.service->native();
    if (native && (entry.service->client().application == application)) {
      native->lose();
    }
  }
}

void NativeServer::ringFailed(uint32_t timeline) {
  auto *ring = (timeline < kTimelines) ? device_.rings[timeline] : nullptr;
  if (!ring) {
    return;
  }
  for (auto &entry : contexts_) {
    auto *native = entry.service->native();
    if (native && ring->pending(native->vm())) {
      native->lose();
    }
  }
}
} // namespace desktop::amdgpu
