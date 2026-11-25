#include <gpu/native.h>
#include <gpu/progress.h>

#include <base/async.h>
#include <base/channel.h>
#include <base/clock.h>
#include <base/executor.h>
#include <base/files.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/readiness.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/event.h>
#include <base/system/futex.h>
#include <base/system/object.h>
#include <base/vmar.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <display.capnp.h>
#include <display.rpc.h>
#include <gpu.capnp.h>
#include <gpu.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <exception>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
struct Completion;

// A sync file not yet made readable: the other end of the event pair whose watched end its
// descriptors hold, and the submissions it waits for. See desktop_gpu_sync_file_export.
struct PendingSyncFile {
  // The watched end's object ID, by which a descriptor holding it is recognized.
  uint64_t id = 0;
  desktop::EventHandle signaler;
  std::vector<uint32_t> timelines;
  std::vector<uint64_t> completions;
};
} // namespace

// Every RPC runs on `executor`, which whichever thread is making a call drives while no other
// thread is: an uncontended call runs on its own thread, as a single-threaded client would. A call
// made while another thread drives is queued to that driver, which runs it alongside its own, and
// its thread waits for it alone. When the driver's own call ends with others outstanding, one of
// their threads takes over. See call().
struct desktop_gpu {
  desktop::base::Executor executor;

  // Guards the fields below it, up to epoch.
  std::mutex lock;

  // Calls not yet started on the executor, and whether a packet has been sent to wake the driver
  // for them.
  std::vector<std::function<void()>> queued;
  bool woken = false;

  // Whether a thread is driving the executor, and how many calls are queued or running.
  bool driving = false;
  uint32_t outstanding = 0;

  // A futex word changed whenever a call ends or the driver stops driving, which is what a waiting
  // thread waits for.
  int epoch = 0;

  // The driver's own call, whose end stops the executor. Used only by the driving thread.
  Completion *driverCall = nullptr;

  std::unique_ptr<desktop::base::rpc::Client> transport;
  std::unique_ptr<desktop::rpc::Gpu::Client> client;
  std::string device;
  uint32_t protocol = 0;
  std::vector<uint8_t> capset;
  uint32_t capsetVersion = 0;
  uint32_t blobAlignment = 0;
  uint32_t maxTimelines = 0;
  uint64_t apertureSize = 0;
  std::vector<uint64_t> presentModifiers;
  // Reached as a display's accelerator: the display, which says which of its outputs are lit for
  // resources to be presented on. Null otherwise, as for a gpu device.
  std::unique_ptr<desktop::base::rpc::Client> displayTransport;
  std::unique_ptr<desktop::rpc::Display::Client> display;
};

struct desktop_gpu_context {
  desktop_gpu *gpu = nullptr;
  std::unique_ptr<desktop::base::rpc::Client> transport;
  std::unique_ptr<desktop::rpc::GpuContext::Client> client;

  // The driver's progress page, mapped read-only. Read without the call lock.
  desktop::base::Pageset progressPages;
  desktop::base::Vmar progressMapping;
  desktop_gpu_progress *progress = nullptr;

  // Sync files not yet readable, and the thread that makes them so as their submissions complete,
  // started with the first. Guarded by syncLock.
  std::mutex syncLock;
  std::condition_variable syncAdded;
  std::vector<PendingSyncFile> pendingSyncFiles;
  std::thread syncWatcher;
  bool syncStopping = false;
};

struct desktop_gpu_resource {
  desktop_gpu *gpu = nullptr;
  // The context that made it, or null for an import.
  desktop_gpu_context *context = nullptr;
  std::unique_ptr<desktop::base::rpc::Client> transport;
  std::unique_ptr<desktop::rpc::GpuResource::Client> client;
  desktop::base::Pageset pages;
  desktop::base::Vmar mapping;
  void *address = nullptr;
  size_t size = 0;
  uint32_t commandId = 0;
  // Opened from a descriptor: destroying it closes only this channel to the resource.
  bool imported = false;
};

namespace {

// One call's end, signaled by its task on the driving thread and waited for by the thread that made
// the call.
struct Completion {
  explicit Completion(desktop_gpu &gpu) : gpu(gpu) {}

  // The caller may return as soon as `done` is set, so nothing here is touched after it.
  void signal() {
    auto &owner = gpu;
    auto mine = owner.driverCall == this;
    {
      std::lock_guard held(owner.lock);
      --owner.outstanding;
    }
    __atomic_store_n(&done, 1, __ATOMIC_RELEASE);
    if (mine) {
      owner.executor.stop();
    }
    __atomic_fetch_add(&owner.epoch, 1, __ATOMIC_RELEASE);
    desktop::base::futexWake(&owner.epoch, std::numeric_limits<size_t>::max());
  }

  bool finished() const { return __atomic_load_n(&done, __ATOMIC_ACQUIRE); }

  desktop_gpu &gpu;
  int done = 0;
};

// Any protocol, for callers that want a display's GPU whatever it speaks.
constexpr uint32_t kAnyProtocol = UINT32_MAX;

// Takes `channel` as the GPU if it speaks `protocol`, reading its capabilities into `gpu`.
// Otherwise closes it, leaving `gpu` without a channel.
desktop::base::Async<bool> adopt(desktop_gpu &gpu, desktop::base::Channel channel,
                                 uint32_t protocol) {
  gpu.transport = std::make_unique<desktop::base::rpc::Client>(gpu.executor, std::move(channel),
                                                               desktop::rpc::Gpu::kInterfaceId);
  gpu.client = std::make_unique<desktop::rpc::Gpu::Client>(*gpu.transport);
  gpu.transport->start();

  auto capabilities = co_await gpu.client->capabilitiesRequest().send();
  auto spoken =
      capabilities.ok() ? static_cast<uint32_t>(capabilities.results().getProtocol()) : 0u;
  if (capabilities.ok() && ((protocol == kAnyProtocol) || (spoken == protocol))) {
    auto capset = capabilities.results().getCapset();
    gpu.device = capabilities.results().getDevice().cStr();
    gpu.protocol = spoken;
    gpu.capset.assign(capset.begin(), capset.end());
    gpu.capsetVersion = capabilities.results().getCapsetVersion();
    gpu.blobAlignment = capabilities.results().getBlobAlignment();
    gpu.maxTimelines = capabilities.results().getMaxTimelines();
    gpu.apertureSize = capabilities.results().getApertureSize();
    gpu.presentModifiers.clear();
    for (auto modifier : capabilities.results().getPresentModifiers()) {
      gpu.presentModifiers.push_back(modifier);
    }
    co_return true;
  }

  gpu.transport->stop();
  gpu.client.reset();
  gpu.transport.reset();
  co_return false;
}

// The first GPU speaking `protocol`, trying each `gpu/*` device in the order the registry lists
// them. With `display`, instead the accelerator of `display/0`, whatever it speaks, which is the
// GPU that can present on that display.
desktop::base::Task openGpu(desktop_gpu &gpu, uint32_t protocol, bool display, bool &okay,
                            Completion &done) {
  if (!desktop::base::bootstrapChannel().isValid()) {
    done.signal();
    co_return;
  }

  auto devices = co_await desktop::base::openService(gpu.executor, "devices");
  if (!devices.ok()) {
    desktop::base::logWarning("Opening the device registry for GPU access failed with %ld.",
                              static_cast<long>(devices.status()));
    done.signal();
    co_return;
  }

  desktop::base::Channel devicesChannel = devices.handles.service.take();
  desktop::base::rpc::Client devicesTransport(gpu.executor, std::move(devicesChannel),
                                              desktop::rpc::DeviceRegistry::kInterfaceId);
  desktop::rpc::DeviceRegistry::Client deviceRegistry(devicesTransport);
  devicesTransport.start();

  if (!display) {
    auto listGpus = deviceRegistry.listRequest();
    listGpus.setClass("gpu");
    auto gpus = co_await listGpus.send();
    std::vector<std::string> names;
    if (gpus.ok()) {
      for (auto name : gpus.results().getDevices()) {
        names.emplace_back(name.cStr());
      }
    }
    for (const auto &name : names) {
      auto openGpuDevice = deviceRegistry.openRequest();
      openGpuDevice.setName(name.c_str());
      auto device = co_await openGpuDevice.send();
      if (device.ok() && (co_await adopt(gpu, device.handles.device.take(), protocol))) {
        okay = true;
        break;
      }
    }
  } else {
    auto openDisplay = deviceRegistry.openRequest();
    openDisplay.setName("display/0");
    auto opened = co_await openDisplay.send();
    if (opened.ok()) {
      // Kept open for desktop_gpu_display_outputs.
      gpu.displayTransport = std::make_unique<desktop::base::rpc::Client>(
          gpu.executor, opened.handles.device.take(), desktop::rpc::Display::kInterfaceId);
      gpu.display = std::make_unique<desktop::rpc::Display::Client>(*gpu.displayTransport);
      gpu.displayTransport->start();
      auto accelerated = co_await gpu.display->acceleratorRequest().send();
      if (accelerated.ok()) {
        okay = co_await adopt(gpu, accelerated.handles.gpu.take(), kAnyProtocol);
      }
      if (!okay) {
        gpu.displayTransport->stop();
        gpu.display.reset();
        gpu.displayTransport.reset();
      }
    }
  }

  devicesTransport.stop();
  done.signal();
}

desktop::base::Task createContext(desktop_gpu &gpu, const char *name, uint32_t timelines,
                                  desktop_gpu_context *&result, Completion &done) {
  auto request = gpu.client->createContextRequest();
  request.setName(name);
  request.setTimelines(timelines);
  // This process pays for the memory the driver allocates for the context. The handle lets the
  // driver make it do so and nothing else; kTransfer is only what sending it takes.
  try {
    request.handles.payer =
        desktop::base::ProcessRef(desktop::kCurrentProcess)
            .duplicate(desktop::ProcessRights::kCharge | desktop::ProcessRights::kTransfer);
  } catch (const std::exception &error) {
    desktop::base::logWarning("Creating GPU context %s failed: %s", name, error.what());
    done.signal();
    co_return;
  }
  auto created = co_await request.send();
  if (created.ok()) {
    auto context = std::make_unique<desktop_gpu_context>();
    context->gpu = &gpu;
    try {
      constexpr size_t kPage = 0x1000;
      context->progressPages = desktop::base::Pageset{created.handles.progress.release()};
      context->progressMapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, kPage);
      context->progress = reinterpret_cast<desktop_gpu_progress *>(context->progressMapping.map(
          context->progressPages, kPage, desktop::MemoryPermissions::kRead,
          desktop::MemoryCache::kWriteBack, 0, context->progressMapping.start()));
    } catch (const std::exception &error) {
      desktop::base::logWarning("Mapping GPU context %s's progress page failed: %s", name,
                                error.what());
      done.signal();
      co_return;
    }
    context->transport = std::make_unique<desktop::base::rpc::Client>(
        gpu.executor, created.handles.context.take(), desktop::rpc::GpuContext::kInterfaceId);
    context->client = std::make_unique<desktop::rpc::GpuContext::Client>(*context->transport);
    context->transport->start();
    result = context.release();
  } else {
    desktop::base::logWarning("Creating GPU context %s failed with %ld.", name,
                              static_cast<long>(created.status()));
  }
  done.signal();
}

desktop::base::Task powerReport(desktop_gpu &gpu, std::string &text, bool &okay, Completion &done) {
  auto answer = co_await gpu.client->powerReportRequest().send();
  okay = answer.ok();
  if (okay) {
    text = answer.results().getReport().cStr();
  }
  done.signal();
}

// Copies a name into one of the C interface's fixed buffers, cut to fit.
template <size_t N> void copyName(char (&into)[N], capnp::Text::Reader name) {
  auto copied = std::min(name.size(), N - 1);
  memcpy(into, name.cStr(), copied);
  into[copied] = 0;
}

desktop::base::Task powerSample(desktop_gpu &gpu, desktop_gpu_power_reading &sample, bool &okay,
                                Completion &done) {
  auto answer = co_await gpu.client->powerSampleRequest().send();
  okay = answer.ok();
  if (okay) {
    auto results = answer.results();
    sample.graphics_mhz = results.getGraphicsClock();
    sample.fabric_mhz = results.getFabricClock();
    sample.busy = results.getBusy();
    sample.graphics_on = results.getGraphicsOn() ? 1 : 0;

    auto rings = results.getRings();
    sample.ring_count = rings.size();
    sample.idle_count = 0;
    sample.work_count = 0;
    for (uint32_t ring = 0; ring < rings.size(); ++ring) {
      auto from = rings[ring];
      if (ring < sample.ring_capacity) {
        auto &into = sample.rings[ring];
        copyName(into.name, from.getName());
        into.pending = from.getPending();
        into.idle_now = from.getIdleNow();
        copyName(into.idle_after, from.getIdleAfter());
      }

      for (auto idle : from.getIdle()) {
        if (sample.idle_count < sample.idle_capacity) {
          auto &into = sample.idle[sample.idle_count];
          into.ring = ring;
          copyName(into.before, idle.getBefore());
          copyName(into.after, idle.getAfter());
          into.count = idle.getCount();
          into.microseconds = idle.getMicroseconds();
          auto lengths = idle.getLengths();
          for (size_t bucket = 0; bucket < DESKTOP_GPU_IDLE_LENGTHS; ++bucket) {
            into.lengths[bucket] =
                bucket < lengths.size() ? lengths[static_cast<unsigned>(bucket)] : 0;
          }
        }
        ++sample.idle_count;
      }

      for (auto work : from.getWork()) {
        if (sample.work_count < sample.work_capacity) {
          auto &into = sample.work[sample.work_count];
          into.ring = ring;
          copyName(into.application, work.getApplication());
          into.submissions = work.getSubmissions();
          into.microseconds = work.getMicroseconds();
        }
        ++sample.work_count;
      }
    }
  }
  done.signal();
}

desktop::base::Task destroyContext(desktop_gpu_context &context, bool &okay, Completion &done) {
  auto destroyed = co_await context.client->destroyRequest().send();
  okay = destroyed.ok();
  if (!okay) {
    desktop::base::logWarning("Destroying a GPU context failed with %ld.",
                              static_cast<long>(destroyed.status()));
  }
  done.signal();
}

desktop::base::Task submit(desktop_gpu_context &context, const void *command, size_t size,
                           uint32_t timeline, const uint64_t *dependencies, size_t dependencyCount,
                           uint64_t &completion, bool &okay, Completion &done) {
  auto request = context.client->submitRequest();
  request.setCommand(capnp::Data::Reader(static_cast<const uint8_t *>(command), size));
  request.setTimeline(static_cast<uint8_t>(timeline));
  auto list = request.initDependencies(dependencyCount);
  for (size_t index = 0; index < dependencyCount; ++index) {
    list.set(index, dependencies[index]);
  }
  auto submitted = co_await request.send();
  if (submitted.ok()) {
    completion = submitted.results().getCompletion();
    okay = true;
  } else {
    desktop::base::logWarning("Submitting %llu GPU command bytes on timeline %u failed with %ld.",
                              static_cast<unsigned long long>(size), timeline,
                              static_cast<long>(submitted.status()));
  }
  done.signal();
}

// Takes `channel` as a GpuResource driven through `context`'s GPU, reading its size and command ID.
// Null, with the channel closed, if it does not answer.
desktop::base::Async<desktop_gpu_resource *> adoptResource(desktop_gpu &gpu,
                                                           desktop::base::Channel channel) {
  auto resource = std::make_unique<desktop_gpu_resource>();
  resource->gpu = &gpu;
  resource->transport = std::make_unique<desktop::base::rpc::Client>(
      gpu.executor, std::move(channel), desktop::rpc::GpuResource::kInterfaceId);
  resource->client = std::make_unique<desktop::rpc::GpuResource::Client>(*resource->transport);
  resource->transport->start();

  auto information = co_await resource->client->infoRequest().send();
  if (information.ok() && information.results().getSize() <= std::numeric_limits<size_t>::max()) {
    resource->size = static_cast<size_t>(information.results().getSize());
    resource->commandId = information.results().getCommandId();
    co_return resource.release();
  }
  if (!information.ok()) {
    desktop::base::logWarning("Reading GPU blob information failed with %ld.",
                              static_cast<long>(information.status()));
  } else {
    desktop::base::logWarning("The GPU blob service returned an unsupported size.");
  }
  resource->transport->stop();
  co_return nullptr;
}

desktop::base::Task createResource(desktop_gpu_context &context, uint32_t memory, uint32_t flags,
                                   uint64_t blobId, uint64_t size, desktop_gpu_resource *&result,
                                   Completion &done) {
  auto request = context.client->createBlobRequest();
  request.setMemory(memory);
  request.setFlags(flags);
  request.setBlobId(blobId);
  request.setSize(size);
  auto created = co_await request.send();
  if (!created.ok()) {
    desktop::base::logWarning("Creating a %llu-byte GPU blob in memory class %u failed with %ld.",
                              static_cast<unsigned long long>(size), memory,
                              static_cast<long>(created.status()));
    done.signal();
    co_return;
  }

  result = co_await adoptResource(*context.gpu, created.handles.resource.take());
  if (result) {
    result->context = &context;
  }
  done.signal();
}

// Through `gpu`'s own connection rather than the channel as it is, so the import can do what that
// connection's resources can: present, for a display's GPU.
desktop::base::Task importResource(desktop_gpu &gpu, desktop::ChannelHandle channel,
                                   desktop_gpu_resource *&result, Completion &done) {
  auto request = gpu.client->adoptRequest();
  request.handles.resource = desktop::base::Channel(channel);
  auto adopted = co_await request.send();
  if (adopted.ok()) {
    result = co_await adoptResource(gpu, adopted.handles.resource.take());
  } else {
    desktop::base::logWarning("Importing a GPU blob failed with %ld.",
                              static_cast<long>(adopted.status()));
  }
  if (result) {
    result->imported = true;
  }
  done.signal();
}

desktop::base::Task attachResource(desktop_gpu_context &context, desktop::ChannelHandle channel,
                                   desktop_gpu_resource *&result, Completion &done) {
  auto request = context.client->attachRequest();
  request.handles.resource = desktop::base::Channel(channel);
  auto attached = co_await request.send();
  if (attached.ok()) {
    result = co_await adoptResource(*context.gpu, attached.handles.resource.take());
  } else if (attached.status() != desktop::SystemCallError::kNoCall) {
    desktop::base::logWarning("Attaching a GPU blob failed with %ld.",
                              static_cast<long>(attached.status()));
  }
  if (result) {
    result->context = &context;
  }
  done.signal();
}

desktop::base::Task shareResource(desktop_gpu_resource &resource, desktop::ChannelHandle &shared,
                                  Completion &done) {
  auto answer = co_await resource.client->shareRequest().send();
  if (answer.ok()) {
    shared = answer.handles.resource.release();
  } else if (answer.status() != desktop::SystemCallError::kNoCall) {
    desktop::base::logWarning("Sharing a GPU blob failed with %ld.",
                              static_cast<long>(answer.status()));
  }
  done.signal();
}

desktop::base::Task destroyResource(desktop_gpu_resource &resource, bool &okay, Completion &done) {
  auto destroyed = co_await resource.client->destroyRequest().send();
  okay = destroyed.ok();
  if (!okay) {
    desktop::base::logWarning("Destroying a GPU blob failed with %ld.",
                              static_cast<long>(destroyed.status()));
  }
  done.signal();
}

desktop::base::Task mapResource(desktop_gpu_resource &resource, void *requested, bool &okay,
                                Completion &done) {
  auto mapped = co_await resource.client->mapRequest().send();
  if (mapped.ok()) {
    try {
      resource.pages = desktop::base::Pageset{mapped.handles.pages.release()};
      if (resource.pages.size() < resource.size) {
        throw std::length_error("the pages are smaller than the resource");
      }
      resource.mapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, resource.size,
                                                      reinterpret_cast<uintptr_t>(requested));
      resource.address = reinterpret_cast<void *>(resource.mapping.map(
          resource.pages, resource.size, desktop::MemoryPermissions::kReadWrite,
          static_cast<desktop::MemoryCache>(mapped.results().getCache()), 0,
          resource.mapping.start()));
      okay = true;
    } catch (const std::exception &error) {
      desktop::base::logWarning("Mapping a GPU blob failed: %s", error.what());
      resource.address = nullptr;
      resource.mapping = {};
      resource.pages = {};
    }
  } else {
    desktop::base::logWarning("Requesting a GPU blob mapping failed with %ld.",
                              static_cast<long>(mapped.status()));
  }
  done.signal();
}

desktop::base::Task resourcePages(desktop_gpu_resource &resource, uint64_t &pages, uint64_t &size,
                                  uint32_t &cache, bool &okay, Completion &done) {
  auto mapped = co_await resource.client->mapRequest().send();
  okay = mapped.ok();
  if (okay) {
    pages = static_cast<uint64_t>(mapped.handles.pages.release());
    size = resource.size;
    cache = mapped.results().getCache();
  } else {
    desktop::base::logWarning("Requesting a GPU blob's pages failed with %ld.",
                              static_cast<long>(mapped.status()));
  }
  done.signal();
}

desktop::base::Task unmapResource(desktop_gpu_resource &resource, bool &okay, Completion &done) {
  auto unmapped = co_await resource.client->unmapRequest().send();
  okay = unmapped.ok();
  if (!okay) {
    desktop::base::logWarning("Revoking a GPU blob mapping failed with %ld.",
                              static_cast<long>(unmapped.status()));
  }
  done.signal();
}

desktop::base::Task presentResource(desktop_gpu_resource &resource,
                                    const desktop_gpu_presentation &presentation,
                                    uint32_t &timeline, uint64_t &completion, bool &okay,
                                    Completion &done) {
  auto request = resource.client->presentRequest();
  request.setWidth(presentation.width);
  request.setHeight(presentation.height);
  request.setFormat(presentation.format);
  request.setStride(presentation.stride);
  request.setOffset(presentation.offset);
  request.setWait(presentation.flags & DESKTOP_GPU_PRESENT_WAIT);
  request.setModifier(presentation.modifier);
  request.setOutput(presentation.output);
  request.setMetaOffset(presentation.meta_offset);
  request.setMetaPitch(presentation.meta_pitch);
  auto presented = co_await request.send();
  okay = presented.ok();
  if (okay) {
    timeline = presented.results().getTimeline();
    completion = presented.results().getCompletion();
  } else if (presented.status() != desktop::SystemCallError::kNotReady) {
    desktop::base::logWarning("Presenting a GPU blob failed with %ld.",
                              static_cast<long>(presented.status()));
  }
  done.signal();
}

// The display's lit outputs, in the order it lists them, as many as `capacity` holds; `count` is
// how many there are.
desktop::base::Task listOutputs(desktop_gpu &gpu, desktop_gpu_display_output *outputs,
                                uint32_t capacity, uint32_t &count, bool &okay, Completion &done) {
  // Drivers count generations from 1, so this is answered at once.
  auto request = gpu.display->outputsRequest();
  request.setSince(0);
  auto listed = co_await request.send();
  okay = listed.ok();
  if (!okay) {
    desktop::base::logWarning("Listing the display's outputs failed with %ld.",
                              static_cast<long>(listed.status()));
    done.signal();
    co_return;
  }
  count = 0;
  for (auto output : listed.results().getOutputs()) {
    auto mode = output.getMode();
    if (!output.getLit() || !mode.getWidth() || !mode.getHeight()) {
      continue;
    }
    if (count < capacity) {
      auto &into = outputs[count];
      into = {};
      into.identifier = output.getIdentifier();
      into.width = mode.getWidth();
      into.height = mode.getHeight();
      into.refresh_millihertz = mode.getRefreshMillihertz();
      auto connector = output.getConnector();
      auto length = std::min<size_t>(connector.size(), sizeof(into.connector) - 1);
      memcpy(into.connector, connector.cStr(), length);
      into.connector[length] = 0;
    }
    ++count;
  }
  done.signal();
}

// Runs plain work on the executor thread, for what must not race the transports: stopping them and
// destroying the objects that hold them.
desktop::base::Task perform(std::function<void()> work, Completion &done) {
  work();
  done.signal();
  co_return;
}

// Starts the queued calls. Runs on the driving thread.
void startQueued(desktop_gpu &gpu) {
  std::vector<std::function<void()>> taken;
  {
    std::lock_guard held(gpu.lock);
    taken.swap(gpu.queued);
    gpu.woken = false;
  }

  for (auto &start : taken) {
    start();
  }
}

// A packet from a thread that queued a call while this one drives. It belongs to no binding, so the
// executor hands it here.
void takeQueued(const desktop::PortPacket &packet) {
  if (packet.type == desktop::PortPacket::Type::kUser) {
    startQueued(*reinterpret_cast<desktop_gpu *>(packet.key));
  }
}

// Drives the executor until `mine` ends, running every call queued meanwhile, then leaves the
// executor to a waiting thread if calls are still outstanding.
void drive(desktop_gpu &gpu, Completion &mine) {
  gpu.driverCall = &mine;
  for (;;) {
    startQueued(gpu);
    if (mine.finished()) {
      break;
    }
    gpu.executor.run(takeQueued);
    if (mine.finished()) {
      break;
    }
  }
  gpu.driverCall = nullptr;

  auto others = false;
  {
    std::lock_guard held(gpu.lock);
    gpu.driving = false;
    others = gpu.outstanding != 0;
  }

  if (others) {
    __atomic_fetch_add(&gpu.epoch, 1, __ATOMIC_RELEASE);
    desktop::base::futexWake(&gpu.epoch, std::numeric_limits<size_t>::max());
  }
}

// Makes one call: `make` builds its task on the driving thread, and this returns once the task has
// signaled. Calls from one thread run in order; calls from different threads overlap.
void call(desktop_gpu &gpu, const std::function<desktop::base::Task(Completion &)> &make) {
  Completion done(gpu);
  auto leading = false;
  auto wake = false;
  {
    std::lock_guard held(gpu.lock);
    gpu.queued.push_back([&gpu, &make, &done] { gpu.executor.spawn(make(done)); });
    ++gpu.outstanding;
    if (!gpu.driving) {
      gpu.driving = true;
      leading = true;
    } else {
      wake = !std::exchange(gpu.woken, true);
    }
  }

  // One packet per batch, so a burst of calls cannot fill the port.
  if (wake) {
    desktop::PortPacket packet{};
    packet.key = reinterpret_cast<uintptr_t>(&gpu);
    packet.type = desktop::PortPacket::Type::kUser;
    auto status = desktop::base::portSend(gpu.executor.port(), &packet);
    if (status != desktop::SystemCallError::kSuccess) {
      desktop::base::logError("Waking the thread driving GPU calls failed with %ld.",
                              static_cast<long>(status));
      std::terminate();
    }
  }

  while (!leading) {
    // Read first, so a change after the checks below ends the wait.
    auto epoch = __atomic_load_n(&gpu.epoch, __ATOMIC_ACQUIRE);
    if (done.finished()) {
      return;
    }

    {
      std::lock_guard held(gpu.lock);
      if (!gpu.driving) {
        gpu.driving = true;
        leading = true;
        break;
      }
    }

    desktop::base::futexWait(&gpu.epoch, epoch, desktop::kDeadlineNever);
  }

  drive(gpu, done);
}

// Stops every transport, then runs what stopping them queued. Called with no other call in flight,
// so nothing is left for another thread to drive.
void stopCalls(desktop_gpu &gpu) {
  call(gpu, [&gpu](Completion &done) {
    return perform(
        [&gpu] {
          if (gpu.transport) {
            gpu.transport->stop();
          }
          if (gpu.displayTransport) {
            gpu.displayTransport->stop();
          }
        },
        done);
  });
  gpu.executor.drain();
}

// Whether every submission a sync file waits for has completed, counting a lost context's as
// completed, as desktop_gpu_completed does by not answering 0.
bool syncFileDone(desktop_gpu_context &context, const PendingSyncFile &file) {
  for (size_t index = 0; index < file.timelines.size(); ++index) {
    if (!desktop_gpu_completed(&context, file.timelines[index], file.completions[index])) {
      return false;
    }
  }
  return true;
}

// Makes a sync file readable and lets its signaling end go. A holder that has already closed every
// descriptor of it leaves no peer, which is no error.
void signalSyncFile(PendingSyncFile &file) {
  (void)desktop::base::eventSignalPeer(file.signaler, 0, desktop::base::kReadinessReadable);
  (void)desktop::base::handleClose(file.signaler);
  file.signaler = desktop::EventHandle();
}

// Makes readable, and forgets, every pending sync file whose submissions have completed, or every
// one with `all`. Called holding syncLock.
void signalCompletedSyncFiles(desktop_gpu_context &context, bool all) {
  std::erase_if(context.pendingSyncFiles, [&](PendingSyncFile &file) {
    if (!all && !syncFileDone(context, file)) {
      return false;
    }
    signalSyncFile(file);
    return true;
  });
}

// The longest the sync file thread waits for progress before looking again. Stopping it wakes the
// progress word without changing it, which a thread about to wait would miss, so this bounds how
// long destroying a context can take.
constexpr uint64_t kSyncFileWatchSlice = 100'000'000; // nanoseconds

// The context's sync file thread: waits for progress while any sync file is pending and makes those
// whose submissions have completed readable. The generation is read before the check, so a
// completion after the check ends the wait; a sync file added meanwhile was checked by the thread
// that added it, after adding it.
void watchSyncFiles(desktop_gpu_context *context) {
  std::unique_lock held(context->syncLock);
  while (!context->syncStopping) {
    if (context->pendingSyncFiles.empty()) {
      context->syncAdded.wait(held);
      continue;
    }
    auto generation = desktop_gpu_progress_generation(context);
    signalCompletedSyncFiles(*context, false);
    if (context->pendingSyncFiles.empty()) {
      continue;
    }
    held.unlock();
    (void)desktop_gpu_wait_progress(context, generation, kSyncFileWatchSlice);
    held.lock();
  }
}

// Ends the sync file thread, making every sync file still pending readable, since the context's
// submissions count as completed once it is gone. The thread may be waiting for progress, so the
// progress page's word is woken, which needs only that it can be read; one about to wait misses
// that and notices within kSyncFileWatchSlice.
void stopSyncFiles(desktop_gpu_context &context) {
  {
    std::lock_guard held(context.syncLock);
    context.syncStopping = true;
    signalCompletedSyncFiles(context, true);
  }
  context.syncAdded.notify_all();
  if (context.progress) {
    (void)desktop::base::futexWake(reinterpret_cast<int *>(&context.progress->generation),
                                   std::numeric_limits<size_t>::max());
  }
  if (context.syncWatcher.joinable()) {
    context.syncWatcher.join();
  }
}

} // namespace

desktop_gpu *desktop_gpu_open(uint32_t protocol) {
  auto gpu = std::unique_ptr<desktop_gpu>(new (std::nothrow) desktop_gpu());
  if (!gpu || !gpu->executor.valid()) {
    return nullptr;
  }

  bool okay = false;
  call(*gpu, [&](Completion &done) { return openGpu(*gpu, protocol, false, okay, done); });
  if (!okay) {
    stopCalls(*gpu);
    return nullptr;
  }
  return gpu.release();
}

desktop_gpu *desktop_gpu_open_display() {
  auto gpu = std::unique_ptr<desktop_gpu>(new (std::nothrow) desktop_gpu());
  if (!gpu || !gpu->executor.valid()) {
    return nullptr;
  }

  bool okay = false;
  call(*gpu, [&](Completion &done) { return openGpu(*gpu, 0, true, okay, done); });
  if (!okay) {
    stopCalls(*gpu);
    return nullptr;
  }
  return gpu.release();
}

int desktop_gpu_display_outputs(desktop_gpu *gpu, desktop_gpu_display_output *outputs,
                                uint32_t *count) {
  if (!gpu || !count || (*count && !outputs) || !gpu->display) {
    return -1;
  }
  auto capacity = *count;
  bool okay = false;
  call(*gpu,
       [&](Completion &done) { return listOutputs(*gpu, outputs, capacity, *count, okay, done); });
  return okay ? 0 : -1;
}

void desktop_gpu_close(desktop_gpu *gpu) {
  if (!gpu) {
    return;
  }
  stopCalls(*gpu);
  delete gpu;
}

int desktop_gpu_get_capabilities(desktop_gpu *gpu, desktop_gpu_capabilities *capabilities) {
  if (!gpu || !capabilities) {
    return -1;
  }
  capabilities->device = gpu->device.c_str();
  capabilities->protocol = gpu->protocol;
  capabilities->capset = gpu->capset.data();
  capabilities->capset_size = gpu->capset.size();
  capabilities->capset_version = gpu->capsetVersion;
  capabilities->blob_alignment = gpu->blobAlignment;
  capabilities->max_timelines = gpu->maxTimelines;
  capabilities->aperture_size = gpu->apertureSize;
  capabilities->present_modifiers = gpu->presentModifiers.data();
  capabilities->present_modifier_count = gpu->presentModifiers.size();
  return 0;
}

int desktop_gpu_power_report(desktop_gpu *gpu, char *report, size_t capacity) {
  if (!gpu || !report || !capacity) {
    return -1;
  }
  std::string text;
  bool okay = false;
  call(*gpu, [&](Completion &done) { return powerReport(*gpu, text, okay, done); });
  if (!okay) {
    return -1;
  }
  auto copied = std::min(text.size(), capacity - 1);
  memcpy(report, text.data(), copied);
  report[copied] = 0;
  return static_cast<int>(text.size());
}

int desktop_gpu_power_sample(desktop_gpu *gpu, desktop_gpu_power_reading *sample) {
  if (!gpu || !sample || (sample->ring_capacity && !sample->rings) ||
      (sample->idle_capacity && !sample->idle) || (sample->work_capacity && !sample->work)) {
    return -1;
  }
  bool okay = false;
  call(*gpu, [&](Completion &done) { return powerSample(*gpu, *sample, okay, done); });
  return okay ? 0 : -1;
}

desktop_gpu_context *desktop_gpu_context_create(desktop_gpu *gpu, const char *name,
                                                uint32_t timelines) {
  if (!gpu || !name || !timelines || timelines > gpu->maxTimelines) {
    return nullptr;
  }
  desktop_gpu_context *context = nullptr;
  call(*gpu, [&](Completion &done) { return createContext(*gpu, name, timelines, context, done); });
  return context;
}

void desktop_gpu_context_destroy(desktop_gpu_context *context) {
  if (!context) {
    return;
  }
  stopSyncFiles(*context);
  auto &gpu = *context->gpu;
  bool okay = false;
  call(gpu, [&](Completion &done) { return destroyContext(*context, okay, done); });
  call(gpu, [&](Completion &done) {
    return perform(
        [context] {
          context->transport->stop();
          delete context;
        },
        done);
  });
}

int desktop_gpu_submit(desktop_gpu_context *context, const void *command, size_t size,
                       uint32_t timeline, const uint64_t *dependencies, size_t dependencyCount,
                       uint64_t *completion) {
  if (!context || !command || !size || !completion || timeline > UINT8_MAX ||
      (dependencyCount && !dependencies)) {
    return -1;
  }
  bool okay = false;
  call(*context->gpu, [&](Completion &done) {
    return submit(*context, command, size, timeline, dependencies, dependencyCount, *completion,
                  okay, done);
  });
  return okay ? 0 : -1;
}

desktop_gpu_resource *desktop_gpu_resource_create(desktop_gpu_context *context, uint32_t memory,
                                                  uint32_t flags, uint64_t blobId, uint64_t size) {
  if (!context || !size) {
    return nullptr;
  }
  desktop_gpu_resource *resource = nullptr;
  call(*context->gpu, [&](Completion &done) {
    return createResource(*context, memory, flags, blobId, size, resource, done);
  });
  return resource;
}

void desktop_gpu_resource_destroy(desktop_gpu_resource *resource) {
  if (!resource) {
    return;
  }
  if (resource->address) {
    (void)desktop_gpu_resource_unmap(resource);
  }
  auto &gpu = *resource->gpu;
  if (!resource->imported) {
    bool okay = false;
    call(gpu, [&](Completion &done) { return destroyResource(*resource, okay, done); });
  }
  call(gpu, [&](Completion &done) {
    return perform(
        [resource] {
          resource->transport->stop();
          delete resource;
        },
        done);
  });
}

uint32_t desktop_gpu_resource_command_id(const desktop_gpu_resource *resource) {
  return resource ? resource->commandId : 0;
}

uint64_t desktop_gpu_resource_size(const desktop_gpu_resource *resource) {
  return resource ? resource->size : 0;
}

void *desktop_gpu_resource_map(desktop_gpu_resource *resource, void *address, size_t *size) {
  if (!resource || resource->address) {
    return nullptr;
  }
  bool okay = false;
  call(*resource->gpu,
       [&](Completion &done) { return mapResource(*resource, address, okay, done); });
  if (!okay) {
    return nullptr;
  }
  if (size) {
    *size = resource->size;
  }
  return resource->address;
}

int desktop_gpu_resource_unmap(desktop_gpu_resource *resource) {
  if (!resource || !resource->address) {
    return resource ? 0 : -1;
  }
  resource->address = nullptr;
  resource->mapping = {};
  resource->pages = {};
  bool okay = false;
  call(*resource->gpu, [&](Completion &done) { return unmapResource(*resource, okay, done); });
  return okay ? 0 : -1;
}

int desktop_gpu_resource_pages(desktop_gpu_resource *resource, uint64_t *pages, uint64_t *size,
                               uint32_t *cache) {
  if (!resource || !pages || !size || !cache) {
    return -1;
  }
  bool okay = false;
  call(*resource->gpu, [&](Completion &done) {
    return resourcePages(*resource, *pages, *size, *cache, okay, done);
  });
  return okay ? 0 : -1;
}

int desktop_gpu_resource_export(desktop_gpu_resource *resource, int *descriptor) {
  const auto *files = desktop::base::fileOperations();
  if (!resource || !descriptor || !files || !files->wrapHandle) {
    return -1;
  }
  desktop::ChannelHandle shared;
  call(*resource->gpu, [&](Completion &done) { return shareResource(*resource, shared, done); });
  if (!shared.isValid()) {
    return -1;
  }
  // A new channel end has every right, and the handle keeps them through the descriptor.
  return files->wrapHandle(shared, desktop::HandleRights(desktop::ChannelRights::kAll), descriptor)
             ? -1
             : 0;
}

desktop_gpu_resource *desktop_gpu_resource_import(desktop_gpu *gpu, int descriptor) {
  const auto *files = desktop::base::fileOperations();
  if (!gpu || !files || !files->readHandle) {
    return nullptr;
  }
  desktop::Handle held;
  desktop::HandleRights rights;
  if (files->readHandle(descriptor, &held, &rights)) {
    return nullptr;
  }
  desktop_gpu_resource *resource = nullptr;
  call(*gpu, [&](Completion &done) {
    return importResource(*gpu, desktop::ChannelHandle(static_cast<uint64_t>(held)), resource,
                          done);
  });
  return resource;
}

desktop_gpu_resource *desktop_gpu_resource_attach(desktop_gpu_context *context, int descriptor) {
  const auto *files = desktop::base::fileOperations();
  if (!context || !files || !files->readHandle) {
    return nullptr;
  }
  desktop::Handle held;
  desktop::HandleRights rights;
  if (files->readHandle(descriptor, &held, &rights)) {
    return nullptr;
  }
  desktop_gpu_resource *resource = nullptr;
  call(*context->gpu, [&](Completion &done) {
    return attachResource(*context, desktop::ChannelHandle(static_cast<uint64_t>(held)), resource,
                          done);
  });
  return resource;
}

int desktop_gpu_resource_present(desktop_gpu_resource *resource,
                                 const desktop_gpu_presentation *presentation, uint32_t *timeline,
                                 uint64_t *completion) {
  if (!resource || !presentation || !timeline || !completion) {
    return -1;
  }
  bool okay = false;
  call(*resource->gpu, [&](Completion &done) {
    return presentResource(*resource, *presentation, *timeline, *completion, okay, done);
  });
  return okay ? 0 : -1;
}

int desktop_gpu_mapping_writeback(const void *address, size_t size) {
  auto result = desktop::base::cacheWriteback(address, size);
  if (result != desktop::SystemCallError::kSuccess) {
    desktop::base::logWarning("Writing back a GPU mapping failed with %ld.",
                              static_cast<long>(result));
    return -1;
  }
  return 0;
}

int desktop_gpu_mapping_invalidate(void *address, size_t size) {
  auto result = desktop::base::cacheInvalidate(address, size);
  if (result != desktop::SystemCallError::kSuccess) {
    desktop::base::logWarning("Invalidating a GPU mapping failed with %ld.",
                              static_cast<long>(result));
    return -1;
  }
  return 0;
}

int desktop_gpu_completed(desktop_gpu_context *context, uint32_t timeline, uint64_t completion) {
  if (!context || timeline >= DESKTOP_GPU_MAX_TIMELINES) {
    return -1;
  }
  auto *progress = context->progress;
  auto sequence = static_cast<uint32_t>(completion);
  if (__atomic_load_n(&progress->completed[timeline], __ATOMIC_ACQUIRE) >= sequence) {
    return 1;
  }
  return __atomic_load_n(&progress->lost, __ATOMIC_ACQUIRE) ? -1 : 0;
}

uint32_t desktop_gpu_progress_generation(desktop_gpu_context *context) {
  return context ? __atomic_load_n(&context->progress->generation, __ATOMIC_ACQUIRE) : 0;
}

int desktop_gpu_wait_progress(desktop_gpu_context *context, uint32_t generation, uint64_t timeout) {
  if (!context) {
    return -1;
  }

  auto deadline = desktop::kDeadlineNever;
  if (timeout != UINT64_MAX) {
    deadline = desktop::base::systemDeadline(desktop::base::deadlineAfter(
        std::chrono::nanoseconds(timeout > INT64_MAX ? INT64_MAX : timeout)));
  }

  auto status = desktop::base::futexWait(reinterpret_cast<int *>(&context->progress->generation),
                                         static_cast<int>(generation), deadline);
  return status == desktop::SystemCallError::kTimedOut ? 1 : 0;
}

int desktop_gpu_sync_file_export(desktop_gpu_context *context, const uint32_t *timelines,
                                 const uint64_t *completions, size_t count, int *descriptor) {
  const auto *files = desktop::base::fileOperations();
  if (!context || !descriptor || (count && (!timelines || !completions)) || !files ||
      !files->wrapHandle) {
    return -1;
  }
  PendingSyncFile file;
  try {
    file.timelines.assign(timelines, timelines + count);
    file.completions.assign(completions, completions + count);
  } catch (const std::bad_alloc &) {
    return -1;
  }
  if (std::ranges::any_of(file.timelines, [](uint32_t timeline) {
        return timeline >= DESKTOP_GPU_MAX_TIMELINES;
      })) {
    return -1;
  }

  // The descriptor holds the watched end with only the rights to watch it and pass it on, so its
  // holders cannot set its bits.
  desktop::EventHandle watched;
  if (desktop::base::eventCreate(&watched, &file.signaler) != desktop::SystemCallError::kSuccess) {
    return -1;
  }
  desktop::ObjectInfo about{};
  desktop::Handle held;
  const auto rights = desktop::HandleRights(desktop::base::kReadinessWatchRights);
  const bool made =
      (desktop::base::objectInfo(watched, &about) == desktop::SystemCallError::kSuccess) &&
      (desktop::base::handleDuplicate(watched, rights, &held) ==
       desktop::SystemCallError::kSuccess);
  (void)desktop::base::handleClose(watched);
  if (!made) {
    (void)desktop::base::handleClose(file.signaler);
    return -1;
  }
  // wrapHandle takes the handle whether or not it succeeds.
  if (files->wrapHandle(held, rights, descriptor)) {
    (void)desktop::base::handleClose(file.signaler);
    return -1;
  }
  file.id = about.id;

  if (syncFileDone(*context, file)) {
    signalSyncFile(file);
    return 0;
  }

  std::lock_guard locked(context->syncLock);
  try {
    if (!context->syncWatcher.joinable()) {
      context->syncWatcher = std::thread(watchSyncFiles, context);
    }
    context->pendingSyncFiles.push_back(std::move(file));
  } catch (const std::exception &) {
    // With no thread to make it readable, it is made readable now: waiting on it then orders
    // nothing, which is better than waiting forever.
    desktop::base::logWarning("A GPU sync file could not be watched, so it is signaled at once.");
    signalSyncFile(file);
    return 0;
  }
  // Completed since the check above, perhaps after the thread last looked.
  signalCompletedSyncFiles(*context, false);
  context->syncAdded.notify_all();
  return 0;
}

int desktop_gpu_sync_file_submissions(desktop_gpu_context *context, int descriptor,
                                      uint32_t *timelines, uint64_t *completions, size_t capacity) {
  const auto *files = desktop::base::fileOperations();
  if (!context || (capacity && (!timelines || !completions)) || !files || !files->readHandle) {
    return -1;
  }
  desktop::Handle held;
  desktop::HandleRights rights;
  if (files->readHandle(descriptor, &held, &rights)) {
    return -1;
  }
  desktop::ObjectInfo about{};
  uint32_t signals = 0;
  const bool known =
      (desktop::base::objectInfo(held, &about) == desktop::SystemCallError::kSuccess) &&
      (about.type == desktop::ObjectType::kEvent) &&
      (desktop::base::objectSignals(held, &signals) == desktop::SystemCallError::kSuccess);
  (void)desktop::base::handleClose(held);
  if (!known) {
    return -1;
  }

  {
    std::lock_guard locked(context->syncLock);
    for (const auto &file : context->pendingSyncFiles) {
      if (file.id != about.id) {
        continue;
      }
      const auto count = std::min(capacity, file.timelines.size());
      std::copy_n(file.timelines.begin(), count, timelines);
      std::copy_n(file.completions.begin(), count, completions);
      return static_cast<int>(file.timelines.size());
    }
  }

  // Not pending here: readable already, whoever made it, or another's to wait for. The signals were
  // read before the list, so one this context made readable after the read is found readable then.
  return (desktop::base::readinessOf(signals) & desktop::base::kReadinessReadable) ? 0 : -1;
}
