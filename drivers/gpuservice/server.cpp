/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Native GPU service
 *   Desktop Drivers
 **********************************************************/
#include "server.h"

#include <algorithm>
#include <base/channel.h>
#include <base/log.h>
#include <base/process.h>
#include <exception>
#include <gpu.capnp.h>
#include <gpu/progress.h>
#include <optional>
#include <set>

namespace desktop::gpuservice {
namespace {

// Blob sizes and the CPU's view of them are in pages.
constexpr uint32_t kBlobAlignment = 4096;

// createBlob's memory and flags, as virtio-gpu gives them (VIRTGPU_BLOB_MEM_HOST3D and
// VIRTGPU_BLOB_FLAG_USE_MAPPABLE in virtgpu_drm.h).
constexpr uint32_t kBlobMemoryHost3d = 2;
constexpr uint32_t kBlobFlagMappable = 1;

// A token's fields: the context in the top 24 bits, the timeline in the next 8, the sequence in the
// low 32.
uint64_t token(uint32_t context, uint32_t timeline, uint32_t sequence) {
  return (uint64_t{context & 0xffffff} << 40) | (uint64_t{timeline} << 32) | sequence;
}
} // namespace

class ResourceService;

// One client's GpuContext: its BackendContext, and the resources made through it. Commands run one
// submission at a time, in the order they arrive, so a later call from the client sees an earlier
// one's effects.
class ContextService : public rpc::GpuContext::Service {
public:
  // Both defined after ResourceService, which their members need whole.
  ContextService(Server &server, uint32_t id, uint32_t timelines, bool presents, Client client,
                 std::unique_ptr<BackendContext> native);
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

  BackendContext *native() { return native_.get(); }
  const BackendContext *native() const { return native_.get(); }

  // Who made the context.
  const Client &client() const { return client_; }

  Device &device() { return server_.device_; }

  Backend &backend() { return server_.backend_; }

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

  // The resource ID a new resource has: `asked`, or the next free one if it is zero. Empty if a
  // resource has the one asked for.
  std::optional<uint32_t> pickId(uint32_t asked);

  // Serves `object`, or the response memory if it is null, on a new channel, whose other end is
  // returned.
  base::Channel serve(BackendObject *object, uint64_t blobId, uint64_t size, uint32_t flags);

  Server &server_;
  uint32_t id_;
  uint32_t timelines_;
  // Whether createBlob's resources may be presented.
  bool presents_;
  Client client_;
  std::unique_ptr<BackendContext> native_;
  base::AsyncMutex lock_{server_.device_.executor};
  std::vector<Entry> resources_;
  // The resource IDs in use, and where to look for the next free one.
  std::set<uint32_t> ids_;
  uint32_t nextResourceId_ = 1;
  bool closing_ = false;
};

// One blob: the response memory (blob ID 0) or a buffer a command made, served on each channel it
// has been given on: the context's own, which createBlob or attach answered with, and any share or
// adopt made since. The context releases it when the last closes, or at once by destroy or the
// context's closing. A buffer released while a share or adoption is open keeps its memory until the
// last of those closes, and can still be attached through them. Each channel may present or not, as
// the connection it was made or adopted through could; a share is like the channel it came from.
class ResourceService : public rpc::GpuResource::Service {
public:
  ResourceService(ContextService &owner, BackendObject *object, uint64_t blobId, uint64_t size,
                  uint32_t flags)
      : owner_(owner), object_(object), blobId_(blobId), size_(size), flags_(flags) {}

  // Serves the resource on another channel, which may present if `presents`: the context's own, or,
  // if `shared`, one that keeps the memory once the context has released it.
  void serve(base::Channel channel, bool presents, bool shared) {
    auto id = channel.id();
    auto server =
        std::make_unique<rpc::GpuResource::Server>(owner_.executor(), std::move(channel), *this);
    server->onEnded([](void *opaque) { static_cast<ResourceService *>(opaque)->ended(); }, this);
    server->start();
    ++channels_;
    servers_.push_back({std::move(server), id, presents, shared});
  }

  // The buffer's memory, for a context to attach. Null for the response memory, for a buffer that
  // may not be shared, and once nothing here holds it.
  std::shared_ptr<BackendMemory> memory() const {
    return object_ ? owner_.native()->memory(*object_) : memory_;
  }

  // Whether this resource is served on the channel whose object ID is `channel`, and can still be
  // served on another.
  bool serves(uint64_t channel) const {
    return available() &&
           std::any_of(servers_.begin(), servers_.end(), [channel](const auto &served) {
             return (served.channel == channel) && !served.server->finished();
           });
  }

  // Whether it has been released, and nothing uses this service any more.
  bool reclaimable() const { return closed_ && finished(); }

  // Closes every channel but those that keep the memory, as when the context closes, so a call on
  // one fails rather than waiting for an answer.
  void hangUp() {
    for (auto &served : servers_) {
      if (!memory_ || !served.shared) {
        served.server->close();
      }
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
    if (!available()) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    auto presents = presentsFor(context.replyTarget());
    auto pair = base::Channel::create();
    serve(std::move(pair.first), presents, true);
    context.handles.resource = std::move(pair.second);
    context.reply();
  }

  base::rpc::Handled info(InfoContext context) override {
    if (!available()) {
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
    if (!(flags_ & kBlobFlagMappable)) {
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

  // Shows this buffer on the display's output `output`, as the backend presents it
  // (Backend::present). The completion is on the backend's presentTimeline, and is reached when the
  // buffer is on the screen.
  base::rpc::Handled present(PresentContext context) override {
    auto *native = owner_.native();
    auto request = context.params();
    if (closed_ || !native) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    if (!presentsFor(context.replyTarget())) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto timeline = owner_.backend().presentTimeline();
    if (!object_ || (owner_.timelines_ <= timeline)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    Presentation presentation{.output = request.getOutput(),
                              .width = request.getWidth(),
                              .height = request.getHeight(),
                              .format = request.getFormat(),
                              .stride = request.getStride(),
                              .offset = request.getOffset(),
                              .modifier = request.getModifier(),
                              .metaOffset = request.getMetaOffset(),
                              .metaPitch = request.getMetaPitch()};

    // With `wait`, the answer waits for the flip too. The state is shared with the flip's
    // completion, which may outlive this call's frame only if the call is abandoned.
    struct Shown {
      explicit Shown(base::Executor &executor) : waiters(executor) {}
      bool done = false;
      base::Waiters waiters;
    };
    auto wait = request.getWait();
    auto shown = std::make_shared<Shown>(owner_.executor());
    auto presented = co_await owner_.backend().present(*native, *object_, presentation, [shown] {
      shown->done = true;
      shown->waiters.notify();
    });
    if (presented.error != SystemCallError::kSuccess) {
      context.fail(presented.error);
      co_return;
    }
    while (wait && !shown->done) {
      co_await shown->waiters;
    }
    context.results().setCompletion(token(owner_.id_, timeline, presented.sequence));
    context.results().setTimeline(timeline);
    context.reply();
  }

  base::rpc::Handled destroy(DestroyContext context) override {
    co_await owner_.device().untilAwake();
    close();
    context.reply();
  }

  // Releases the buffer once the GPU is done with it, or the response memory, which the context can
  // then make again. The buffer's memory stays while a channel that keeps it is open.
  void close() {
    if (closed_) {
      return;
    }
    if (object_ && kept()) {
      memory_ = memory();
    }
    closed_ = true;
    if (object_) {
      owner_.ids_.erase(object_->resourceId);
      if (owner_.native()) {
        owner_.native()->release(object_->resourceId);
      }
    } else if (owner_.native()) {
      owner_.native()->releaseResponses();
    }
    object_ = nullptr;
  }

private:
  struct Served {
    std::unique_ptr<rpc::GpuResource::Server> server;
    // The object ID of the end served, which Gpu.adopt finds the resource by.
    uint64_t channel;
    bool presents;
    // Whether it was given by share or adopt, so it keeps the memory, rather than the context's
    // own.
    bool shared;
  };

  // Whether there is still something here: the context's resource, or memory kept since.
  bool available() const { return !closed_ || memory_; }

  // Whether a channel that keeps the memory is open.
  bool kept() const {
    return std::any_of(servers_.begin(), servers_.end(), [](const auto &served) {
      return served.shared && !served.server->finished();
    });
  }

  // A channel closed.
  void ended() {
    if (!--channels_) {
      close();
    }
    if (memory_ && !kept()) {
      // Freed once the device can be reached, as a buffer is.
      owner_.executor().spawn(
          [](Device &device, std::shared_ptr<BackendMemory> memory) -> base::Task {
            co_await device.untilAwake();
            memory.reset();
          }(owner_.device(), std::move(memory_)));
    }
  }

  // Whether the channel a call arrived on may present.
  bool presentsFor(const base::rpc::ReplyTarget &target) const {
    return std::any_of(servers_.begin(), servers_.end(), [&target](const auto &served) {
      return (&served.server->transport() == target.server) && served.presents;
    });
  }

  ContextService &owner_;
  BackendObject *object_;
  uint64_t blobId_;
  uint64_t size_;
  uint32_t flags_;
  // Whether the context has released it, so object_ is gone.
  bool closed_ = false;
  // The buffer's memory since then, for the channels that keep it.
  std::shared_ptr<BackendMemory> memory_;
  unsigned channels_ = 0;
  std::vector<Served> servers_;
};

ContextService::ContextService(Server &server, uint32_t id, uint32_t timelines, bool presents,
                               Client client, std::unique_ptr<BackendContext> native)
    : server_(server), id_(id), timelines_(timelines), presents_(presents),
      client_(std::move(client)), native_(std::move(native)) {}

ContextService::~ContextService() = default;

std::optional<uint32_t> ContextService::pickId(uint32_t asked) {
  if (asked) {
    return ids_.contains(asked) ? std::nullopt : std::optional(asked);
  }
  while (!nextResourceId_ || ids_.contains(nextResourceId_)) {
    ++nextResourceId_;
  }
  return nextResourceId_++;
}

base::Channel ContextService::serve(BackendObject *object, uint64_t blobId, uint64_t size,
                                    uint32_t flags) {
  std::erase_if(resources_, [](const Entry &entry) { return entry.service->reclaimable(); });
  auto pair = base::Channel::create();
  auto service = std::make_unique<ResourceService>(*this, object, blobId, size, flags);
  service->serve(std::move(pair.first), presents_, false);
  resources_.push_back({std::move(service)});
  return std::move(pair.second);
}

base::rpc::Handled ContextService::createBlob(CreateBlobContext context) {
  auto memory = context.params().getMemory();
  auto flags = context.params().getFlags();
  auto blobId = context.params().getBlobId();
  auto size = context.params().getSize();
  auto commandId = context.params().getCommandId();
  if (closing_ || !native_) {
    context.fail(SystemCallError::kCanceled);
    co_return;
  }
  // Nothing is shared with another device or process, so only mappability is offered.
  if ((memory != kBlobMemoryHost3d) || (flags & ~kBlobFlagMappable) || !size ||
      (size % kBlobAlignment) || (!blobId && !(flags & kBlobFlagMappable))) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }

  auto held = co_await lock_.lock();
  if (closing_ || !native_) {
    context.fail(SystemCallError::kCanceled);
    co_return;
  }
  BackendObject *object = nullptr;
  if (!blobId) {
    if (!native_->createResponses(size)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
  } else {
    auto id = pickId(commandId);
    if (!id) {
      context.fail(SystemCallError::kExists);
      co_return;
    }
    object = native_->claim(blobId, size, *id);
    if (!object) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    ids_.insert(*id);
  }
  context.handles.resource = serve(object, blobId, size, flags);
  context.reply();
}

// The given channel is found as Gpu.adopt finds one. The new resource is this context's, as if it
// had made it, so its command ID names it here.
base::rpc::Handled ContextService::attach(AttachContext context) {
  auto given = context.paramHandles.resource.take();
  auto commandId = context.params().getCommandId();
  uint64_t peer = 0;
  try {
    peer = given.valid() ? given.peerId() : 0;
  } catch (const std::exception &) {
  }
  if (closing_ || !native_) {
    context.fail(SystemCallError::kCanceled);
    co_return;
  }

  // Found with the lock held, and attached without suspending, so its holders cannot let the memory
  // go in between.
  co_await device().untilAwake();
  auto held = co_await lock_.lock();
  if (closing_ || !native_) {
    context.fail(SystemCallError::kCanceled);
    co_return;
  }
  auto *resource = peer ? server_.serving(peer) : nullptr;
  auto memory = resource ? resource->memory() : nullptr;
  if (!memory) {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }
  auto id = pickId(commandId);
  if (!id) {
    context.fail(SystemCallError::kExists);
    co_return;
  }
  auto *object = native_->attach(memory, *id);
  if (!object) {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }
  ids_.insert(*id);
  context.handles.resource = serve(object, 0, object->size(), 0);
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
        (static_cast<int32_t>(native_->progress().page().completed[on] - sequence) < 0)) {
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
    resource.service->hangUp();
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

Server::Server(Device &device, Backend &backend, std::string name)
    : device_(device), backend_(backend), name_(std::move(name)), capset_(backend.capset()) {}

Server::~Server() = default;

base::rpc::Handled Server::capabilities(CapabilitiesContext context, bool display) {
  context.results().setDevice(name_);
  context.results().setProtocol(backend_.protocol());
  context.results().setCapsetVersion(backend_.capsetVersion());
  context.results().setCapset(capnp::Data::Reader(capset_.data(), capset_.size()));
  context.results().setApertureSize(backend_.apertureSize(display));
  context.results().setBlobAlignment(kBlobAlignment);
  context.results().setMaxTimelines(backend_.maxTimelines());
  auto modifiers = backend_.presentModifiers();
  if (!modifiers.empty()) {
    auto list = context.results().initPresentModifiers(static_cast<unsigned>(modifiers.size()));
    for (unsigned index = 0; index < modifiers.size(); ++index) {
      list.set(index, modifiers[index]);
    }
  }
  context.reply();
  co_return;
}

base::rpc::Handled Server::createContext(CreateContextContext context, bool presents,
                                         Client client) {
  auto timelines = context.params().getTimelines();
  auto name = context.params().getName();
  if (!timelines || (timelines > DESKTOP_GPU_MAX_TIMELINES) || (name.size() > 63)) {
    context.fail(SystemCallError::kInvalid);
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

  if (client.guest) {
    client.program = name.cStr();
  }
  const char *who = client.application.empty() ? "a client" : client.application.c_str();
  if (barred(client)) {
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
    if (held >= (client.guest ? kContextsPerGuest : kContextsPerClient)) {
      base::logWarning("No GPU context for %s (%s): it holds %zu, the most it may.", who,
                       name.cStr(), held);
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
  }

  const char *reason = nullptr;
  auto native = backend_.createContext(client, reason);
  if (!native) {
    base::logWarning("No GPU context for %s: %s.", name.cStr(), reason);
    context.fail(SystemCallError::kNotReady);
    co_return;
  }

  PagesetHandle progress;
  try {
    progress =
        native->progress()
            .pages()
            .duplicate(PagesetRights::kTransfer | PagesetRights::kRead | PagesetRights::kObserve)
            .release();
  } catch (const std::exception &) {
    context.fail(SystemCallError::kNoMemory);
    co_return;
  }

  base::logInfo("GPU context %u for %s %s, made by %s.", nextId_, name.cStr(),
                native->describe().c_str(), who);
  auto pair = base::Channel::create();
  auto service = std::make_unique<ContextService>(
      *this, nextId_++, std::min<uint32_t>(timelines, backend_.maxTimelines()), presents,
      std::move(client), std::move(native));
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
base::rpc::Handled Server::adopt(AdoptContext context, bool presents) {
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
  resource->serve(std::move(pair.first), presents, true);
  context.handles.resource = std::move(pair.second);
  context.reply();
}

ResourceService *Server::serving(uint64_t channel) {
  for (auto &entry : contexts_) {
    if (auto *resource = entry.service->serving(channel)) {
      return resource;
    }
  }
  return nullptr;
}

base::rpc::Handled Server::powerReport(PowerReportContext context) {
  auto report = powerReport_ ? powerReport_() : std::string();
  context.results().setReport(report.c_str());
  context.reply();
  co_return;
}

base::rpc::Handled Server::powerSample(PowerSampleContext context) {
  if (!powerSample_) {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }
  powerSample_(context.results());
  context.reply();
  co_return;
}

size_t Server::contextCount() const {
  return static_cast<size_t>(
      std::count_if(contexts_.begin(), contexts_.end(),
                    [](const Entry &entry) { return entry.service->native() != nullptr; }));
}

void Server::visit(const std::function<void(BackendContext &, const Client &)> &visit) {
  for (auto &entry : contexts_) {
    if (auto *native = entry.service->native()) {
      visit(*native, entry.service->client());
    }
  }
}

void Server::fail() {
  device_.failed = true;
  for (auto &entry : contexts_) {
    if (auto *native = entry.service->native()) {
      native->lose();
    }
  }
  release();
}

std::string Server::culprit(const Client &client, bool whole) {
  if (!client.guest) {
    return client.application;
  }
  auto guest = std::to_string(client.session) + "/";
  return whole ? guest : guest + client.program;
}

void Server::blame(const Client &client) {
  // A client the driver cannot name is the display's accelerator or the driver itself.
  if (client.application.empty()) {
    return;
  }
  auto now = std::chrono::steady_clock::now();
  std::erase_if(hangs_, [now](const Hang &past) { return now - past.at > kHangWindow; });
  auto program = culprit(client, false);
  auto guest = culprit(client, true);
  hangs_.push_back({now, program, guest});
  auto of = [this](const std::string &who, std::string Hang::*field) {
    return static_cast<size_t>(
        std::count_if(hangs_.begin(), hangs_.end(),
                      [&who, field](const Hang &past) { return past.*field == who; }));
  };

  std::string barring;
  if (client.guest && (of(guest, &Hang::guest) > kHangsPerGuest)) {
    barring = guest;
    base::logError("Not serving %s's virtual machine the GPU any more: its programs hung it more "
                   "than %zu times in a minute.",
                   client.application.c_str(), kHangsPerGuest);
  } else if (of(program, &Hang::program) > kHangsPerProgram) {
    barring = program;
    base::logError("Not serving %s the GPU any more: its work hung it more than %zu times in a "
                   "minute.",
                   client.owner().c_str(), kHangsPerProgram);
  } else {
    return;
  }
  if (!barred_.insert(barring).second) {
    return;
  }
  for (auto &entry : contexts_) {
    auto *native = entry.service->native();
    if (native && barred(entry.service->client())) {
      native->lose();
    }
  }
}
} // namespace desktop::gpuservice
