/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Composing on the GPU
 *   Desktop Core Program
 **********************************************************/
#include "gpu-backend.h"
#include "include/gpu/graphite/Recording.h"
#include "include/gpu/graphite/Surface.h"
#include <base/files.h>
#include <base/log.h>
#include <base/port.h>
#include <base/system/time.h>
#include <drawing/raster.h>
#include <drawing/vulkan.h>
#include <gpu/native.h>
#include <unistd.h>

namespace desktop::compositor {
namespace {
// Microseconds on the monotonic clock, as the compositor counts.
uint64_t monotonicNow() {
  uint64_t nanoseconds = 0;
  if (desktop::base::clockGet(Clock::kMonotonic, &nanoseconds) !=
      desktop::SystemCallError::kSuccess) {
    return 0;
  }
  return nanoseconds / 1000;
}

// What keeps a GPU window buffer valid: the shared image, the compositor's import of its memory,
// and the compositor's own mapping of the pages, for the raster image. Destroyed in reverse: the
// mapping, then the import, then the image, whose memory Graphite frees once nothing submitted
// samples it.
struct Shared {
  std::unique_ptr<drawing::VulkanSharedImage> image;
  desktop_gpu_resource *import = nullptr;
  desktop::base::Vmar mapping;

  ~Shared() {
    mapping = {};
    if (import) {
      desktop_gpu_resource_destroy(import);
    }
  }
};
} // namespace

std::unique_ptr<GpuBackend> GpuBackend::open(uint32_t width, uint32_t height, std::string &why) {
  auto backend = std::unique_ptr<GpuBackend>(new GpuBackend());

  // Checked first, since it costs one call where making a Vulkan context loads Mesa: only a GPU the
  // AMD driver serves can share window memory and present.
  backend->gpu_ = desktop_gpu_open(DESKTOP_GPU_PROTOCOL_AMDGPU_NATIVE);
  if (!backend->gpu_) {
    why = "no GPU speaks the AMD native protocol";
    return nullptr;
  }

  // Without multisampling. The compositor's paths are icons and the cursor, a few dozen pixels
  // across, and a whole-screen redraw that drew them took the GPU 20.7 ms at 200 MHz on the laptop
  // with it, against 1.2 ms for the windows' content alone.
  backend->context_ = drawing::VulkanContext::create(why, drawing::VulkanContext::Use::kDisplay,
                                                     drawing::VulkanContext::Paths::kAtlas);
  if (!backend->context_) {
    return nullptr;
  }
  backend->display_ = drawing::VulkanDisplay::open(*backend->context_, why);
  if (!backend->display_) {
    return nullptr;
  }

  // A present returns before its image is shown, and a pass answers the commits it carried only
  // once it is: until then a buffer they replaced may still be sampled.
  if (!backend->display_->waitsForPresents()) {
    why = backend->context_->deviceName() + " cannot say when a present is on the screen";
    return nullptr;
  }

  auto size = backend->display_->size();
  if (static_cast<uint32_t>(size.width()) != width ||
      static_cast<uint32_t>(size.height()) != height) {
    why = "the Vulkan display is " + std::to_string(size.width()) + "x" +
          std::to_string(size.height()) + ", not the screen's " + std::to_string(width) + "x" +
          std::to_string(height);
    return nullptr;
  }
  backend->width_ = width;
  backend->height_ = height;
  return backend;
}

GpuBackend::~GpuBackend() {
  stopWaiting();
  display_.reset();
  context_.reset();
  if (gpu_) {
    desktop_gpu_close(gpu_);
  }
}

const std::string &GpuBackend::deviceName() const { return context_->deviceName(); }

std::optional<WindowMemory> GpuBackend::make(uint32_t width, uint32_t height, bool translucent,
                                             std::string &why) {
  if (!display_) {
    why = "the GPU backend is closed";
    return std::nullopt;
  }

  auto shared = std::make_shared<Shared>();
  shared->image = context_->makeSharedImage(
      display_->recorder(), {static_cast<int>(width), static_cast<int>(height)}, why, translucent);
  if (!shared->image) {
    return std::nullopt;
  }

  // Opened again through the compositor's own connection to the driver, which gives the pages.
  auto descriptor = shared->image->exportMemory();
  if (descriptor < 0) {
    why = "its memory could not be exported";
    return std::nullopt;
  }
  shared->import = desktop_gpu_resource_import(gpu_, descriptor);
  ::close(descriptor);
  uint64_t handle = 0;
  uint64_t size = 0;
  uint32_t cache = 0;
  if (!shared->import || desktop_gpu_resource_pages(shared->import, &handle, &size, &cache)) {
    why = shared->import ? "its pages could not be had" : "its memory could not be imported";
    return std::nullopt;
  }

  WindowMemory memory;
  auto stride = shared->image->rowBytes();
  try {
    memory.pages = desktop::base::Pageset(desktop::PagesetHandle(handle));
    shared->mapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, size);
    auto *pixels = reinterpret_cast<uint32_t *>(
        shared->mapping.map(memory.pages, size, desktop::MemoryPermissions::kReadWrite,
                            static_cast<desktop::MemoryCache>(cache), 0, shared->mapping.start()));
    memory.raster = drawing::borrowRaster({pixels, width, height, stride, translucent});
  } catch (const std::exception &thrown) {
    why = thrown.what();
    return std::nullopt;
  }
  if (!memory.raster) {
    why = "no image of its pixels";
    return std::nullopt;
  }

  memory.stride = stride;
  memory.translucent = translucent;
  memory.texture = shared->image->image();
  memory.keep = std::move(shared);
  return memory;
}

std::optional<WindowMemory> GpuBackend::attach(desktop::base::Channel resource,
                                               const GpuLayout &layout, std::string &why,
                                               desktop::SystemCallError &error) {
  error = desktop::SystemCallError::kNoCall;
  if (!display_) {
    why = "the GPU backend is closed";
    return std::nullopt;
  }

  // Layouts with compression metadata are refused: the image is sampled in a layout the client goes
  // on writing it in, which only a layout without metadata keeps the same. The display's own
  // layouts are such, and a buffer in one could later be scanned out directly.
  error = desktop::SystemCallError::kInvalid;
  desktop_gpu_capabilities capabilities = {};
  auto offered = layout.modifier == 0;
  if (!offered && !desktop_gpu_get_capabilities(gpu_, &capabilities)) {
    for (size_t index = 0; index < capabilities.present_modifier_count; ++index) {
      offered |= capabilities.present_modifiers[index] == layout.modifier;
    }
  }
  if (!offered) {
    why = "layout " + std::to_string(layout.modifier) + " is not one the compositor samples";
    return std::nullopt;
  }

  // Vulkan imports a descriptor, which the C library makes of the channel.
  const auto *files = desktop::base::fileOperations();
  int descriptor = -1;
  if (!files || !files->wrapHandle ||
      files->wrapHandle(resource.release(), desktop::HandleRights(desktop::ChannelRights::kAll),
                        &descriptor)) {
    why = "no descriptor could stand for the resource";
    error = desktop::SystemCallError::kNoMemory;
    return std::nullopt;
  }

  // The memory's size is the driver's, through the compositor's own connection, which also says
  // whether the resource is this GPU's at all.
  auto *probe = desktop_gpu_resource_import(gpu_, descriptor);
  if (!probe) {
    ::close(descriptor);
    why = "the resource is not this GPU's";
    error = desktop::SystemCallError::kNotFound;
    return std::nullopt;
  }
  auto available = desktop_gpu_resource_size(probe);
  desktop_gpu_resource_destroy(probe);

  drawing::VulkanImageLayout imported{
      {static_cast<int>(layout.width), static_cast<int>(layout.height)},
      layout.stride,
      layout.offset,
      layout.modifier};
  auto image = context_->importImage(display_->recorder(), descriptor, imported, available, why);
  if (!image) {
    ::close(descriptor);
    return std::nullopt;
  }

  WindowMemory memory;
  memory.stride = layout.stride;
  memory.texture = std::move(image);
  return memory;
}

sk_sp<SkImage> GpuBackend::snapshotWorkspace(Scene &scene, const Rectangle &area, bool &failed) {
  failed = false;
  if (!display_ || area.empty()) {
    return nullptr;
  }
  auto &recorder = display_->recorder();
  auto info = SkImageInfo::Make(static_cast<int>(area.width), static_cast<int>(area.height),
                                kBGRA_8888_SkColorType, kOpaque_SkAlphaType);
  auto surface = SkSurfaces::RenderTarget(&recorder, info);
  if (!surface) {
    return nullptr;
  }
  auto *canvas = surface->getCanvas();
  canvas->translate(-static_cast<float>(area.x), -static_cast<float>(area.y));
  scene.paintWorkspace(*canvas, area);
  auto image = surface->makeImageSnapshot();
  auto recording = recorder.snap();
  if (!recording) {
    failed = true;
    return nullptr;
  }
  skgpu::graphite::InsertRecordingInfo insertion;
  insertion.fRecording = recording.get();
  auto inserted =
      context_->graphite().insertRecording(insertion) == skgpu::graphite::InsertStatus::kSuccess;
  // The same queue executes this copy before later presents whose completion releases buffers.
  auto submitted = context_->graphite().submit();
  failed = !inserted || !submitted;
  return failed ? nullptr : image;
}

bool GpuBackend::start(desktop::PortHandle port) {
  port_ = port;
  started_ = pthread_create(&thread_, nullptr, &GpuBackend::wait, this) == 0;
  return started_;
}

SkCanvas *GpuBackend::begin(Scene &scene, bool &busy) {
  busy = false;
  auto *surface = display_ ? display_->acquire(false, &busy) : nullptr;
  if (!surface) {
    return nullptr;
  }

  // What this image holds is the screen as of its last pass, so it is brought up to date first.
  ages_.begin(surface, scene);
  return surface->getCanvas();
}

uint64_t GpuBackend::finish() {
  ages_.finish();
  if (!display_->present()) {
    return 0;
  }

  auto id = display_->lastPresent();
  pthread_mutex_lock(&lock_);
  waiting_.push_back(id);
  pthread_cond_signal(&queued_);
  pthread_mutex_unlock(&lock_);
  return id;
}

// Waits for each queued present in turn, in slices, so close() can end it without a present to
// wait for.
void *GpuBackend::wait(void *argument) {
  auto &backend = *static_cast<GpuBackend *>(argument);
  constexpr uint64_t kSlice = 100'000'000; // Nanoseconds.

  pthread_mutex_lock(&backend.lock_);
  for (;;) {
    while (backend.waiting_.empty() && !backend.stopping_) {
      pthread_cond_wait(&backend.queued_, &backend.lock_);
    }
    if (backend.stopping_) {
      break;
    }
    auto id = backend.waiting_.front();
    pthread_mutex_unlock(&backend.lock_);

    auto result = drawing::VulkanDisplay::Wait::kTimedOut;
    for (;;) {
      result = backend.display_->waitForPresent(id, kSlice);
      if (result != drawing::VulkanDisplay::Wait::kTimedOut) {
        break;
      }
      pthread_mutex_lock(&backend.lock_);
      auto stopping = backend.stopping_;
      pthread_mutex_unlock(&backend.lock_);
      if (stopping) {
        break;
      }
    }

    pthread_mutex_lock(&backend.lock_);
    if (result == drawing::VulkanDisplay::Wait::kTimedOut) {
      break;
    }
    backend.waiting_.pop_front();
    if (result == drawing::VulkanDisplay::Wait::kShown) {
      backend.shown_ = id;
      backend.shownAt_ = monotonicNow();
    } else {
      backend.failed_ = true;
    }
    backend.wakeParked();
    if (backend.failed_) {
      break;
    }
  }
  pthread_mutex_unlock(&backend.lock_);
  return nullptr;
}

void GpuBackend::wakeParked() const {
  if (!parked_) {
    return;
  }

  // The coroutine is resumed on the executor's thread by the stray packet handler in main().
  desktop::PortPacket packet = {.key = reinterpret_cast<uintptr_t>(parked_.address()),
                                .type = desktop::PortPacket::Type::kUser,
                                .status = 0,
                                .signal = {}};
  if (desktop::base::portSend(port_, &packet) != desktop::SystemCallError::kSuccess) {
    desktop::base::logError("Could not tell the compositor a present was shown.");
    return;
  }
  parked_ = {};
}

bool GpuBackend::Shown::await_ready() const {
  pthread_mutex_lock(&backend.lock_);
  auto ready = (backend.shown_ > backend.delivered_) || backend.failed_ || !backend.display_;
  pthread_mutex_unlock(&backend.lock_);
  return ready;
}

bool GpuBackend::Shown::await_suspend(std::coroutine_handle<> handle) const {
  pthread_mutex_lock(&backend.lock_);
  auto ready = (backend.shown_ > backend.delivered_) || backend.failed_ || !backend.display_;
  if (!ready) {
    backend.parked_ = handle;
  }
  pthread_mutex_unlock(&backend.lock_);
  return !ready;
}

uint64_t GpuBackend::Shown::await_resume() const {
  pthread_mutex_lock(&backend.lock_);
  uint64_t result = 0;
  if (backend.display_ && !backend.failed_) {
    result = backend.shown_;
    backend.delivered_ = backend.shown_;
  }
  pthread_mutex_unlock(&backend.lock_);
  return result;
}

bool GpuBackend::failed() const {
  pthread_mutex_lock(&lock_);
  auto failed = failed_;
  pthread_mutex_unlock(&lock_);
  return failed;
}

uint64_t GpuBackend::shownAt() const {
  pthread_mutex_lock(&lock_);
  auto at = shownAt_;
  pthread_mutex_unlock(&lock_);
  return at;
}

uint32_t GpuBackend::collectGpuMicroseconds() {
  if (!display_) {
    return 0;
  }
  display_->checkFinished();
  auto finished = display_->finishedFrames();
  auto newer = finished.count > framesFinished_;
  framesFinished_ = finished.count;
  return newer ? static_cast<uint32_t>(finished.lastGpuNanoseconds / 1000) : 0;
}

void GpuBackend::stopWaiting() {
  if (!started_) {
    return;
  }
  pthread_mutex_lock(&lock_);
  stopping_ = true;
  pthread_cond_signal(&queued_);
  pthread_mutex_unlock(&lock_);
  pthread_join(thread_, nullptr);
  started_ = false;
}

void GpuBackend::close() {
  stopWaiting();
  display_.reset();
  ages_.clear();

  // Whatever awaits shown() learns presenting ended.
  pthread_mutex_lock(&lock_);
  wakeParked();
  waiting_.clear();
  pthread_mutex_unlock(&lock_);
}
} // namespace desktop::compositor
