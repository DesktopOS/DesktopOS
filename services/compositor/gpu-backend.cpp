/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Composing on the GPU
 *   Desktop Core Program
 **********************************************************/
#include "gpu-backend.h"
#include "include/core/SkYUVAInfo.h"
#include "include/gpu/graphite/Context.h"
#include "include/gpu/graphite/Image.h"
#include "include/gpu/graphite/Recorder.h"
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

// What keeps a GPU window buffer valid: the device it was made with, the shared image, the
// compositor's import of its memory, and the compositor's own mapping of the pages, for the raster
// image. Destroyed in reverse: the mapping, then the import, then the image, whose memory Graphite
// frees once nothing submitted samples it, then the device if nothing else holds it.
struct Shared {
  std::shared_ptr<void> device;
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

Scanout::~Scanout() {
  if (resource) {
    desktop_gpu_resource_destroy(resource);
  }
}

std::shared_ptr<GpuDevice> GpuDevice::open(std::string &why) {
  auto device = std::shared_ptr<GpuDevice>(new GpuDevice());

  // Checked first, since it costs a call or two where making a Vulkan context loads Mesa: only a
  // GPU one of the native-context drivers serves shares window memory with clients, and the
  // compositor composes on the one the display presents with. Only a resource reached through the
  // display's GPU may be presented, so client buffers shown as they are go through that connection,
  // and a display without one has everything composed on the first such GPU there is.
  uint32_t protocol = 0;
  if (auto *display = desktop_gpu_open_display()) {
    device->displayGpu_ = std::shared_ptr<desktop_gpu>(display, desktop_gpu_close);
    desktop_gpu_capabilities capabilities{};
    if (!desktop_gpu_get_capabilities(display, &capabilities)) {
      protocol = capabilities.protocol;
    }
  }
  for (auto shares : {DESKTOP_GPU_PROTOCOL_AMDGPU_NATIVE, DESKTOP_GPU_PROTOCOL_XE_NATIVE,
                      DESKTOP_GPU_PROTOCOL_ASAHI_NATIVE}) {
    if ((protocol == shares) || (!device->displayGpu_ && !device->gpu_)) {
      device->gpu_ = desktop_gpu_open(shares);
    }
  }
  if (!device->gpu_) {
    why = device->displayGpu_ ? "the display's GPU does not share memory with windows"
                              : "no GPU shares memory with windows";
    return nullptr;
  }
  if (!device->displayGpu_) {
    desktop::base::logWarning("The display's GPU could not be opened for showing window buffers "
                              "as they are; every frame is composed.");
  }

  // Without multisampling. The compositor's paths are icons and the cursor, a few dozen pixels
  // across, and a whole-screen redraw that drew them took the GPU 20.7 ms at 200 MHz on the laptop
  // with it, against 1.2 ms for the windows' content alone.
  device->context_ = drawing::VulkanContext::create(why, drawing::VulkanContext::Use::kDisplay,
                                                    drawing::VulkanContext::Paths::kAtlas);
  if (!device->context_) {
    return nullptr;
  }
  device->recorder_ =
      device->context_->graphite().makeRecorder(drawing::VulkanContext::recorderOptions());
  if (!device->recorder_) {
    why = "Graphite made no recorder for window buffers";
    return nullptr;
  }
  return device;
}

GpuDevice::~GpuDevice() {
  displayGpu_.reset();
  recorder_.reset();
  context_.reset();
  if (gpu_) {
    desktop_gpu_close(gpu_);
  }
}

const std::string &GpuDevice::name() const { return context_->deviceName(); }

GpuDevice::Memory GpuDevice::memory() const {
  return {context_->memory(),
          {recorder_->currentBudgetedBytes(), recorder_->currentPurgeableBytes(),
           recorder_->maxBudgetedBytes()}};
}

void GpuDevice::trim(std::chrono::milliseconds unused) {
  context_->trim(unused);
  recorder_->performDeferredCleanup(unused);
}

void GpuDevice::freeUnused() {
  context_->freeUnused();
  recorder_->freeGpuResources();
}

drawing::VulkanDisplay::Memory GpuBackend::memory() const {
  return display_ ? display_->memory() : drawing::VulkanDisplay::Memory{};
}

void GpuBackend::trim(std::chrono::milliseconds unused) {
  if (display_) {
    display_->trim(unused);
  }
}

void GpuBackend::freeUnused() {
  if (display_) {
    display_->freeUnused();
  }
}

const sk_sp<SkColorSpace> &GpuBackend::space() const { return display_->space(); }

bool GpuBackend::tenBits() const { return display_->tenBits(); }

bool GpuBackend::setSpace(sk_sp<SkColorSpace> space) {
  if (!display_ || !display_->setSpace(std::move(space))) {
    return false;
  }
  // What the images hold was drawn in the last space.
  ages_.clear();
  return true;
}

std::unique_ptr<GpuBackend> GpuBackend::open(std::shared_ptr<GpuDevice> device, uint32_t output,
                                             const std::string &connector, uint32_t width,
                                             uint32_t height, std::string &why,
                                             sk_sp<SkColorSpace> space, bool wide) {
  auto backend = std::unique_ptr<GpuBackend>(new GpuBackend());
  backend->device_ = std::move(device);
  backend->output_ = output;
  backend->display_ = drawing::VulkanDisplay::open(backend->device_->context(), connector, why,
                                                   std::move(space), wide);
  if (!backend->display_) {
    return nullptr;
  }

  // A present returns before its image is shown, and a pass answers the commits it carried only
  // once it is: until then a buffer they replaced may still be sampled.
  if (!backend->display_->waitsForPresents()) {
    why = backend->device_->name() + " cannot say when a present is on the screen";
    return nullptr;
  }

  auto size = backend->display_->size();
  if (static_cast<uint32_t>(size.width()) != width ||
      static_cast<uint32_t>(size.height()) != height) {
    why = "the Vulkan display is " + std::to_string(size.width()) + "x" +
          std::to_string(size.height()) + ", not the output's " + std::to_string(width) + "x" +
          std::to_string(height);
    return nullptr;
  }
  backend->width_ = width;
  backend->height_ = height;
  return backend;
}

GpuBackend::~GpuBackend() {
  stopWaiting();
  onScreen_.reset();
  waiting_.clear();
  display_.reset();
}

std::shared_ptr<GpuDevice::Plane> GpuDevice::share(SkISize size, bool translucent,
                                                   drawing::Texels holds, std::string &why) {
  auto shared = std::make_shared<Shared>();
  shared->device = shared_from_this();
  shared->image = context_->makeSharedImage(*recorder_, size, why, translucent, holds);
  if (!shared->image) {
    return nullptr;
  }

  // Opened again through the compositor's own connection to the driver, which gives the pages.
  auto descriptor = shared->image->exportMemory();
  if (descriptor < 0) {
    why = "its memory could not be exported";
    return nullptr;
  }
  shared->import = desktop_gpu_resource_import(gpu_, descriptor);
  ::close(descriptor);
  uint64_t handle = 0;
  uint64_t bytes = 0;
  uint32_t cache = 0;
  if (!shared->import || desktop_gpu_resource_pages(shared->import, &handle, &bytes, &cache)) {
    why = shared->import ? "its pages could not be had" : "its memory could not be imported";
    return nullptr;
  }

  auto plane = std::make_shared<Plane>();
  try {
    plane->pages = desktop::base::Pageset(desktop::PagesetHandle(handle));
    shared->mapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, bytes);
    plane->at = reinterpret_cast<uint8_t *>(
        shared->mapping.map(plane->pages, bytes, desktop::MemoryPermissions::kReadWrite,
                            static_cast<desktop::MemoryCache>(cache), 0, shared->mapping.start()));
  } catch (const std::exception &thrown) {
    why = thrown.what();
    return nullptr;
  }
  // The driver lends system memory write-back and frame buffer memory write-combining.
  plane->charged = static_cast<desktop::MemoryCache>(cache) == desktop::MemoryCache::kWriteBack;
  plane->stride = shared->image->rowBytes();
  plane->image = shared->image->image();
  plane->keep = std::move(shared);
  return plane;
}

std::optional<WindowMemory> GpuDevice::make(uint32_t width, uint32_t height, bool translucent,
                                            std::string &why) {
  auto plane = share({static_cast<int>(width), static_cast<int>(height)}, translucent,
                     drawing::Texels::kPixels, why);
  if (!plane) {
    return std::nullopt;
  }

  WindowMemory memory;
  memory.raster = drawing::borrowRaster(
      {reinterpret_cast<uint32_t *>(plane->at), width, height, plane->stride, translucent});
  if (!memory.raster) {
    why = "no image of its pixels";
    return std::nullopt;
  }
  memory.pages = std::move(plane->pages);
  memory.charged = plane->charged;
  memory.stride = plane->stride;
  memory.translucent = translucent;
  memory.texture = plane->image;
  memory.maker = maker();
  memory.keep = std::move(plane->keep);
  return memory;
}

std::optional<WindowMemory> GpuDevice::makeSamples(uint32_t width, uint32_t height,
                                                   const Samples &samples, std::string &why) {
  using drawing::Texels;
  SkISize size{static_cast<int>(width), static_cast<int>(height)};
  SkISize half{static_cast<int>((width + 1) / 2), static_cast<int>(chromaRows(height))};
  auto luma = share(size, false, samples.tenBits ? Texels::kOne16 : Texels::kOne8, why);
  auto chroma =
      luma ? share(half, false, samples.tenBits ? Texels::kTwo16 : Texels::kTwo8, why) : nullptr;
  if (!chroma) {
    return std::nullopt;
  }
  auto texture = sampled(size, samples, luma->image, chroma->image);
  if (!texture) {
    why = "Graphite could not sample its planes as one image";
    return std::nullopt;
  }

  struct Kept {
    std::shared_ptr<void> luma;
    std::shared_ptr<void> chroma;
  };
  WindowMemory memory;
  memory.samples = samples;
  memory.width = width;
  memory.height = height;
  memory.pages = std::move(luma->pages);
  memory.charged = luma->charged && chroma->charged;
  memory.stride = luma->stride;
  memory.lumaAt = luma->at;
  memory.chroma = std::move(chroma->pages);
  memory.chromaStride = chroma->stride;
  memory.chromaAt = chroma->at;
  memory.texture = std::move(texture);
  memory.maker = maker();
  memory.keep = std::make_shared<Kept>(Kept{std::move(luma->keep), std::move(chroma->keep)});
  return memory;
}

sk_sp<SkImage> GpuDevice::sampled(SkISize size, const Samples &samples, sk_sp<SkImage> luma,
                                  sk_sp<SkImage> chroma) {
  auto space = kRec709_Limited_SkYUVColorSpace;
  if (samples.matrix == 0) {
    space = samples.fullRange ? kJPEG_Full_SkYUVColorSpace : kRec601_Limited_SkYUVColorSpace;
  } else if (samples.matrix == 2) {
    space = samples.tenBits ? (samples.fullRange ? kBT2020_10bit_Full_SkYUVColorSpace
                                                 : kBT2020_10bit_Limited_SkYUVColorSpace)
                            : (samples.fullRange ? kBT2020_8bit_Full_SkYUVColorSpace
                                                 : kBT2020_8bit_Limited_SkYUVColorSpace);
  } else if (samples.fullRange) {
    space = kRec709_Full_SkYUVColorSpace;
  }
  SkYUVAInfo info(size, SkYUVAInfo::PlaneConfig::kY_UV, SkYUVAInfo::Subsampling::k420, space);
  sk_sp<SkImage> planes[] = {std::move(luma), std::move(chroma)};
  return SkImages::TextureFromYUVAImages(recorder_.get(), info, planes, nullptr);
}

namespace {
// A descriptor standing for a client's channel, as Vulkan imports one, made by the C library; -1 if
// it could not make one.
int wrapped(desktop::base::Channel channel) {
  const auto *files = desktop::base::fileOperations();
  int descriptor = -1;
  if (!files || !files->wrapHandle ||
      files->wrapHandle(channel.release(), desktop::HandleRights(desktop::ChannelRights::kAll),
                        &descriptor)) {
    return -1;
  }
  return descriptor;
}
} // namespace

bool GpuDevice::probed(int descriptor, uint64_t &available, std::string &why,
                       desktop::SystemCallError &error) {
  // The memory's size is the driver's, through the compositor's own connection, which also says
  // whether the resource is this GPU's at all.
  auto *probe = desktop_gpu_resource_import(gpu_, descriptor);
  if (!probe) {
    why = "the resource is not this GPU's";
    error = desktop::SystemCallError::kNotFound;
    return false;
  }
  available = desktop_gpu_resource_size(probe);
  desktop_gpu_resource_destroy(probe);
  return true;
}

// On a channel the GPU's driver made just now, since where the display's driver is another program
// it asks the GPU's about the buffer on the channel, and the client may have kept its own.
desktop_gpu_resource *GpuDevice::importedForDisplay(int descriptor) {
  desktop_gpu_resource *shown = nullptr;
  if (auto *own = desktop_gpu_resource_import(gpu_, descriptor)) {
    auto shared = -1;
    if (!desktop_gpu_resource_export(own, &shared)) {
      shown = desktop_gpu_resource_import(displayGpu_.get(), shared);
      ::close(shared);
    }
    desktop_gpu_resource_destroy(own);
  }
  return shown;
}

std::optional<WindowMemory> GpuDevice::attach(desktop::base::Channel resource,
                                              desktop::base::Channel chroma,
                                              const GpuLayout &layout,
                                              std::span<const SkISize> showable, std::string &why,
                                              desktop::SystemCallError &error) {
  // Kept with the memory as descriptors, so a device opened later can import it too (reimport).
  auto source = std::make_shared<GpuSource>();
  source->layout = layout;
  auto apart = chroma.valid();
  source->resource = wrapped(std::move(resource));
  source->chroma = apart ? wrapped(std::move(chroma)) : -1;
  if ((source->resource < 0) || (apart && (source->chroma < 0))) {
    why = "no descriptor could stand for the resource";
    error = desktop::SystemCallError::kNoMemory;
    return std::nullopt;
  }
  auto memory = imported(*source, showable, why, error);
  if (memory) {
    memory->source = std::move(source);
  }
  return memory;
}

std::optional<WindowMemory> GpuDevice::reimport(const GpuSource &source, std::string &why,
                                                desktop::SystemCallError &error) {
  return imported(source, {}, why, error);
}

std::optional<WindowMemory> GpuDevice::imported(const GpuSource &source,
                                                std::span<const SkISize> showable, std::string &why,
                                                desktop::SystemCallError &error) {
  const auto &layout = source.layout;
  // Linear, or one of the display's own layouts, so a buffer in one could later be scanned out
  // directly. Those may carry compression metadata, which the client resolves before committing,
  // as Vulkan's present layout does, and which sampling never changes (importImage).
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

  // Each import takes a descriptor of its own, so the source's stay open for the next device.
  uint64_t available = 0;
  auto descriptor = ::dup(source.resource);
  if (descriptor < 0) {
    why = "no descriptor could stand for the resource";
    error = desktop::SystemCallError::kNoMemory;
    return std::nullopt;
  }
  if (!probed(descriptor, available, why, error)) {
    ::close(descriptor);
    return std::nullopt;
  }

  // Video samples: each plane an image of its own on its memory, the chroma's through a resource of
  // its own where the client gave one, and otherwise through another descriptor for the luma's,
  // since each import takes one. Both are in the one layout, with no planes after their own, so one
  // with DCC is refused (importImage), and Intel's compressed Tile4, whose metadata is in flat CCS,
  // is not. Sampled as one image as an acquired buffer's are, and never shown as it is.
  if (layout.samples) {
    using drawing::Texels;
    // An AMD GPU takes an image's address in units of 256 bytes, so a plane must begin on one. A
    // tiled plane must begin on a tile, which the driver checks.
    if ((layout.offset % 256) || (layout.planes.front().offset % 256)) {
      ::close(descriptor);
      why = "its planes do not begin on 256-byte boundaries";
      return std::nullopt;
    }
    auto tenBits = layout.samples->tenBits;
    SkISize size{static_cast<int>(layout.width), static_cast<int>(layout.height)};
    drawing::VulkanImageLayout luma{size,
                                    layout.stride,
                                    layout.offset,
                                    layout.modifier,
                                    {},
                                    false,
                                    tenBits ? Texels::kOne16 : Texels::kOne8};
    drawing::VulkanImageLayout chromaPlane{
        {static_cast<int>((layout.width + 1) / 2), static_cast<int>(chromaRows(layout.height))},
        layout.planes.front().pitch,
        layout.planes.front().offset,
        layout.modifier,
        {},
        false,
        tenBits ? Texels::kTwo16 : Texels::kTwo8};
    auto chromaAvailable = available;
    auto apart = source.chroma >= 0;
    auto second = ::dup(apart ? source.chroma : descriptor);
    if (second < 0) {
      ::close(descriptor);
      why = "no second descriptor could stand for the resource";
      error = desktop::SystemCallError::kNoMemory;
      return std::nullopt;
    }
    if (apart && !probed(second, chromaAvailable, why, error)) {
      ::close(descriptor);
      ::close(second);
      return std::nullopt;
    }
    auto lumaImage = context_->importImage(*recorder_, descriptor, luma, available, why);
    if (!lumaImage) {
      ::close(descriptor);
      ::close(second);
      return std::nullopt;
    }
    auto chromaImage = context_->importImage(*recorder_, second, chromaPlane, chromaAvailable, why);
    if (!chromaImage) {
      ::close(second);
      return std::nullopt;
    }
    auto texture = sampled(size, *layout.samples, std::move(lumaImage), std::move(chromaImage));
    if (!texture) {
      why = "Graphite could not sample its planes as one image";
      return std::nullopt;
    }
    WindowMemory memory;
    memory.samples = layout.samples;
    memory.width = layout.width;
    memory.height = layout.height;
    memory.stride = layout.stride;
    memory.texture = std::move(texture);
    memory.maker = maker();
    memory.keep = shared_from_this();
    return memory;
  }

  drawing::VulkanImageLayout imported{
      {static_cast<int>(layout.width), static_cast<int>(layout.height)},
      layout.stride,
      layout.offset,
      layout.modifier,
      {},
      layout.tenBits};
  for (const auto &plane : layout.planes) {
    imported.planes.push_back({plane.offset, plane.pitch});
  }
  // An opaque buffer an output's size may make up the whole of that output, which can then show it
  // as it is, if the driver takes its layout and memory, which it says only when asked to show it.
  // Made before the import below, which takes the descriptor.
  std::shared_ptr<Scanout> scanout;
  auto fills = std::ranges::any_of(showable, [&layout](const SkISize &size) {
    return (static_cast<uint32_t>(size.width()) == layout.width) &&
           (static_cast<uint32_t>(size.height()) == layout.height);
  });
  if (displayGpu_ && !layout.premultiplied && fills) {
    if (auto *shown = importedForDisplay(descriptor)) {
      scanout = std::make_shared<Scanout>();
      scanout->gpu = displayGpu_;
      scanout->resource = shown;
      scanout->width = layout.width;
      scanout->height = layout.height;
      scanout->stride = layout.stride;
      scanout->offset = layout.offset;
      scanout->modifier = layout.modifier;
      scanout->tenBits = layout.tenBits;
      if (!layout.planes.empty()) {
        scanout->metaOffset = layout.planes.front().offset;
        scanout->metaPitch = layout.planes.front().pitch;
      }
    }
  }

  auto image =
      context_->importImage(*recorder_, descriptor, imported, available, why, layout.premultiplied);
  if (!image) {
    ::close(descriptor);
    return std::nullopt;
  }

  WindowMemory memory;
  memory.stride = layout.stride;
  memory.translucent = layout.premultiplied;
  memory.texture = std::move(image);
  memory.scanout = std::move(scanout);
  memory.maker = maker();
  memory.keep = shared_from_this();
  return memory;
}

sk_sp<SkImage> GpuBackend::snapshotWorkspace(const std::function<void(SkCanvas &)> &paint,
                                             const Rectangle &area, bool &failed) {
  failed = false;
  if (!display_ || area.empty()) {
    return nullptr;
  }
  auto &recorder = display_->recorder();
  // In the space the screen composes in, so described windows are converted once, as on it, and in
  // its depth, so nothing bands as the slide starts.
  auto info = SkImageInfo::Make(static_cast<int>(area.width), static_cast<int>(area.height),
                                kBGRA_8888_SkColorType, kOpaque_SkAlphaType, display_->space());
  auto surface =
      display_->tenBits()
          ? SkSurfaces::RenderTarget(&recorder, info.makeColorType(kBGRA_1010102_SkColorType))
          : nullptr;
  if (!surface) {
    surface = SkSurfaces::RenderTarget(&recorder, info);
  }
  if (!surface) {
    return nullptr;
  }
  auto *canvas = surface->getCanvas();
  canvas->translate(-static_cast<float>(area.x), -static_cast<float>(area.y));
  paint(*canvas);
  auto image = surface->makeImageSnapshot();
  auto recording = recorder.snap();
  if (!recording) {
    failed = true;
    return nullptr;
  }
  skgpu::graphite::InsertRecordingInfo insertion;
  insertion.fRecording = recording.get();
  auto &graphite = device_->context().graphite();
  auto inserted = graphite.insertRecording(insertion) == skgpu::graphite::InsertStatus::kSuccess;
  // The same queue executes this copy before later presents whose completion releases buffers.
  auto submitted = graphite.submit();
  failed = !inserted || !submitted;
  return failed ? nullptr : image;
}

bool GpuBackend::readStill(Scene &scene, const Rectangle &area, const Scene::Still &still,
                           const SkImageInfo &info, drawing::VulkanContext::Read read) {
  if (!display_ || area.empty()) {
    return false;
  }
  auto &recorder = display_->recorder();
  auto surface = SkSurfaces::RenderTarget(&recorder, info);
  if (!surface) {
    return false;
  }
  auto *canvas = surface->getCanvas();
  canvas->clear(SK_ColorTRANSPARENT);
  canvas->translate(-static_cast<float>(area.x), -static_cast<float>(area.y));
  scene.paintStill(*canvas, area, still);
  return device_->context().startReadingPixels(recorder, *surface, info, std::move(read));
}

bool GpuBackend::start(desktop::base::Executor &executor) {
  executor_ = &executor;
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

  auto swapchain = display_->lastPresent();
  pthread_mutex_lock(&lock_);
  auto id = ++nextPresent_;
  waiting_.push_back({id, swapchain, nullptr});
  pthread_cond_signal(&queued_);
  pthread_mutex_unlock(&lock_);
  return id;
}

uint64_t GpuBackend::scan(std::shared_ptr<Scanout> scanout) {
  // What the swapchain images hold is no longer what the screen showed last.
  ages_.clear();

  pthread_mutex_lock(&lock_);
  auto id = ++nextPresent_;
  waiting_.push_back({id, 0, std::move(scanout)});
  pthread_cond_signal(&queued_);
  pthread_mutex_unlock(&lock_);
  return id;
}

bool GpuBackend::takeRefused() {
  pthread_mutex_lock(&lock_);
  auto refused = std::exchange(refused_, false);
  pthread_mutex_unlock(&lock_);
  return refused;
}

// Sees to each queued present in turn: waits for a swapchain image's in slices, so close() can end
// it without a present to wait for, and shows a buffer as it is by presenting it through the
// display's GPU, which answers once it is on the screen. The executor waits for each present to be
// shown before it queues another, so the two kinds reach the display in the order queued.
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
    auto present = backend.waiting_.front();
    pthread_mutex_unlock(&backend.lock_);

    auto result = drawing::VulkanDisplay::Wait::kTimedOut;
    auto refused = false;
    if (present.scanout) {
      // A buffer another output's size is refused here rather than by the driver.
      const auto &scanout = *present.scanout;
      desktop_gpu_presentation presentation = {
          .width = scanout.width,
          .height = scanout.height,
          .format = static_cast<uint32_t>(scanout.tenBits ? DESKTOP_GPU_FORMAT_A2R10G10B10
                                                          : DESKTOP_GPU_FORMAT_B8G8R8X8),
          .stride = scanout.stride,
          .offset = scanout.offset,
          .flags = DESKTOP_GPU_PRESENT_WAIT,
          .modifier = scanout.modifier,
          .output = backend.output_,
          .meta_offset = scanout.metaOffset,
          .meta_pitch = scanout.metaPitch,
      };
      uint32_t timeline = 0;
      uint64_t completion = 0;
      refused = (scanout.width != backend.width_) ||
                ((scanout.height != backend.height_) &&
                 (scanout.height + backend.cameraRows_ != backend.height_)) ||
                (desktop_gpu_resource_present(scanout.resource, &presentation, &timeline,
                                              &completion) != 0);
      result = drawing::VulkanDisplay::Wait::kShown;
    } else {
      for (;;) {
        result = backend.display_->waitForPresent(present.swapchain, kSlice);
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
    }

    // Whatever the screen stopped showing goes once the lock is let go, since closing it is a call
    // to the driver.
    std::shared_ptr<Scanout> replaced;
    pthread_mutex_lock(&backend.lock_);
    if (result == drawing::VulkanDisplay::Wait::kTimedOut) {
      break;
    }
    backend.waiting_.pop_front();
    if (refused) {
      present.scanout->refused = true;
      backend.refused_ = true;
      backend.shown_ = present.id;
    } else if (result == drawing::VulkanDisplay::Wait::kShown) {
      replaced = std::exchange(backend.onScreen_, present.scanout);
      backend.shown_ = present.id;
      backend.shownAt_ = monotonicNow();
    } else {
      backend.failed_ = true;
    }
    backend.wakeParked();
    auto failed = backend.failed_;
    pthread_mutex_unlock(&backend.lock_);
    replaced.reset();
    present.scanout.reset();
    pthread_mutex_lock(&backend.lock_);
    if (failed) {
      break;
    }
  }
  pthread_mutex_unlock(&backend.lock_);
  return nullptr;
}

void GpuBackend::wakeParked() const {
  if (parked_) {
    auto parked = std::move(*parked_);
    parked_.reset();
    parked(true);
  }
}

bool GpuBackend::Shown::await_ready() const {
  pthread_mutex_lock(&backend.lock_);
  auto ready = (backend.shown_ > backend.delivered_) || backend.failed_ || !backend.display_;
  pthread_mutex_unlock(&backend.lock_);
  return ready;
}

bool GpuBackend::Shown::await_suspend(std::coroutine_handle<> handle) {
  pthread_mutex_lock(&backend.lock_);
  auto ready = (backend.shown_ > backend.delivered_) || backend.failed_ || !backend.display_;
  if (!ready) {
    backend.parked_ = woken.sender();
  }
  pthread_mutex_unlock(&backend.lock_);

  // A present the thread saw after the lock was released has already woken this.
  return !ready && woken.await_suspend(handle);
}

uint64_t GpuBackend::Shown::await_resume() {
  (void)woken.await_resume();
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

  // Whatever awaits shown() learns presenting ended. The CPU path's first flush replaces a buffer
  // shown as it is.
  std::deque<Present> abandoned;
  std::shared_ptr<Scanout> shown;
  pthread_mutex_lock(&lock_);
  wakeParked();
  abandoned.swap(waiting_);
  shown = std::move(onScreen_);
  pthread_mutex_unlock(&lock_);
}
} // namespace desktop::compositor
