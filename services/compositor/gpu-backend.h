/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Composing on the GPU
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "ages.h"
#include "buffers.h"
#include "scene.h"
#include <atomic>
#include <base/delivery.h>
#include <base/executor.h>
#include <chrono>
#include <coroutine>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <pthread.h>
#include <span>
#include <string>
#include <vector>

#include <drawing/vulkan.h>

struct desktop_gpu;
struct desktop_gpu_resource;

namespace skgpu::graphite {
class Recorder;
} // namespace skgpu::graphite

namespace desktop::compositor {

// A window buffer the display can show as it is: the client's memory as a resource reached through
// the display's GPU, which may present it, and how it lies in that memory. Destroying it closes
// only that channel; the memory lasts while the client's buffer or the compositor's import of it
// does. See services/windows.md, Showing a buffer as it is.
struct Scanout {
  Scanout() = default;
  ~Scanout();
  Scanout(const Scanout &) = delete;
  Scanout &operator=(const Scanout &) = delete;

  // The display's GPU, kept open while any of its resources is.
  std::shared_ptr<desktop_gpu> gpu;
  desktop_gpu_resource *resource = nullptr;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0;
  uint32_t offset = 0;
  uint64_t modifier = 0;
  // Whether its pixels have ten bits a component (A2R10G10B10) rather than eight (B8G8R8X8).
  bool tenBits = false;
  // Where the compression metadata the display reads is, for a layout with any: the modifier's
  // second plane.
  uint32_t metaOffset = 0;
  uint32_t metaPitch = 0;

  // Set once the display would not show it, after which it is composed as any other buffer.
  std::atomic<bool> refused = false;
};

// The GPU the compositor composes on: the connection to the driver, the Vulkan context on it, and
// the window buffers made and attached through them, which every output composing on it samples in
// place. Each output presents through a GpuBackend of its own on the one device. A buffer keeps the
// device it was made with for as long as it lasts, so a device outlives its backends while any
// buffer of its is in use. See services/windows.md, Backends.
class GpuDevice : public std::enable_shared_from_this<GpuDevice> {
public:
  // Null, with `why`, where the GPU the display presents with, or without one any GPU, does not
  // share memory with windows (only the native-context drivers' do), or no Vulkan context can
  // present.
  static std::shared_ptr<GpuDevice> open(std::string &why);

  ~GpuDevice();
  GpuDevice(const GpuDevice &) = delete;
  GpuDevice &operator=(const GpuDevice &) = delete;

  const std::string &name() const;

  // What WindowMemory::maker holds for the buffers this makes and attaches.
  const void *maker() const { return this; }

  drawing::VulkanContext &context() { return *context_; }

  // The display's GPU, through which client buffers are presented as they are, or null where it
  // cannot be opened, and then nothing is.
  const std::shared_ptr<desktop_gpu> &displayGpu() const { return displayGpu_; }

  // A buffer the client maps and the GPU samples, which the CPU can also read.
  std::optional<WindowMemory> make(uint32_t width, uint32_t height, bool translucent,
                                   std::string &why);

  // What Graphite keeps for the device's context and for the recorder that wraps window buffers;
  // each output's backend keeps its own. See services/windows.md, GPU memory.
  struct Memory {
    drawing::GraphiteMemory context;
    drawing::GraphiteMemory wrapping;
  };
  Memory memory() const;

  // Frees what the context and that recorder keep that nothing has used for `unused`, the context
  // first, since its cleanup learns which GPU work finished and lets go of what that work held.
  void trim(std::chrono::milliseconds unused);

  // Frees everything they keep that nothing uses now.
  void freeUnused();

  // A buffer of video samples the same way: two planes, which Graphite samples as one image,
  // converting them to colors as it does.
  std::optional<WindowMemory> makeSamples(uint32_t width, uint32_t height, const Samples &samples,
                                          std::string &why);

  // A buffer the client drew on the GPU, given by a channel to its GpuResource, which the GPU
  // samples in place: only in a linear layout or one the display can scan out, compressed or not,
  // and only if the layout fits in the memory, as the driver gives its size. Nothing,
  // with `why` and the error Window.attach answers, otherwise. An opaque buffer of pixels the size
  // of one of `showable`, the outputs composing on the GPU, also gets a Scanout, so its output can
  // show it as it is. One of video samples is two images on the memory, sampled as one, as
  // makeSamples makes them, the chroma's on `chroma`'s memory where that is valid. The memory
  // keeps its source, which reimport takes.
  std::optional<WindowMemory> attach(desktop::base::Channel resource, desktop::base::Channel chroma,
                                     const GpuLayout &layout, std::span<const SkISize> showable,
                                     std::string &why, desktop::SystemCallError &error);

  // A buffer another device attached, imported into this one as attach imports it, for the Screen
  // to draw after it opened this device; nothing, with `why`, where this device cannot. The
  // source's descriptors keep the memory, so the client's context may have gone. Never with a
  // Scanout: the buffer's own goes on serving.
  std::optional<WindowMemory> reimport(const GpuSource &source, std::string &why,
                                       desktop::SystemCallError &error);

private:
  GpuDevice() = default;

  // The import attach and reimport make from descriptors of the source's own.
  std::optional<WindowMemory> imported(const GpuSource &source, std::span<const SkISize> showable,
                                       std::string &why, desktop::SystemCallError &error);

  // The client's buffer `descriptor` stands for as the display's GPU has it, or null.
  desktop_gpu_resource *importedForDisplay(int descriptor);

  // Whether the driver says the GpuResource `descriptor` stands for is this GPU's, with its size in
  // `available`; false, with `why` and the error Window.attach answers, otherwise.
  bool probed(int descriptor, uint64_t &available, std::string &why,
              desktop::SystemCallError &error);

  // A shared image's memory as the client and the compositor map it: its pages, where the
  // compositor maps them, their stride, the image Graphite samples, and what keeps it all.
  struct Plane {
    desktop::base::Pageset pages;
    // Whether the pages are system memory, which the driver charges to this process as its
    // context's payer, so it may pass the charge on; frame buffer memory is no process's.
    bool charged = false;
    uint8_t *at = nullptr;
    uint32_t stride = 0;
    sk_sp<SkImage> image;
    std::shared_ptr<void> keep;
  };
  std::shared_ptr<Plane> share(SkISize size, bool translucent, drawing::Texels holds,
                               std::string &why);

  // One image of a plane of luma and one of chroma, `size` samples of luma, which Graphite makes
  // colors of as `samples` says as it samples them; null where it cannot.
  sk_sp<SkImage> sampled(SkISize size, const Samples &samples, sk_sp<SkImage> luma,
                         sk_sp<SkImage> chroma);

  desktop_gpu *gpu_ = nullptr;
  std::unique_ptr<drawing::VulkanContext> context_;
  // What wraps the buffers' images, which any output's recorder then draws. Before the context
  // in destruction.
  std::unique_ptr<skgpu::graphite::Recorder> recorder_;
  std::shared_ptr<desktop_gpu> displayGpu_;
};

// The Scene drawn with Graphite into one output's swapchain images, sampling the device's window
// buffers in place. See services/windows.md, Backends.
//
// A pass is begin(), Scene::composite on the canvas it returns, then finish(), which queues the
// image and returns its present ID without waiting for it to be shown. Each image is redrawn where
// it differs from the last one presented, so a pass draws its own damage and whatever the image
// missed since it was last drawn. Passes of two outputs' backends must not interleave: each is
// drawn and finished before another begins.
//
// A thread of this backend's waits for each present to reach the screen, and the executor learns of
// it by awaiting shown(). That is when a pass's commits may be answered, since until then a buffer
// they replaced may still be sampled.
//
// close() stops presenting. The device, and the buffers made through it, stay valid for their
// clients and for other outputs' backends, and their raster images let the CPU path draw them.
class GpuBackend {
public:
  // Composition onto the display's output `output`, whose connector is `connector`, in `space`
  // (sRGB if null), with ten bits a channel where `wide` and the display offers it. Null, with
  // `why`, where it has no Vulkan display, or it is not `width` by `height`.
  static std::unique_ptr<GpuBackend> open(std::shared_ptr<GpuDevice> device, uint32_t output,
                                          const std::string &connector, uint32_t width,
                                          uint32_t height, std::string &why,
                                          sk_sp<SkColorSpace> space = nullptr, bool wide = false);

  // How many of the output's first rows a buffer shown as it is may leave out, which the display
  // then has black: those beside its camera. Before start().
  void setCameraRows(uint32_t rows) { cameraRows_ = rows; }

  // The space it composes in, and whether in ten bits a channel.
  const sk_sp<SkColorSpace> &space() const;
  bool tenBits() const;

  // Composes in `space` (sRGB if null) from the next pass on, which redraws all of its image.
  // False, leaving it as it was, where it cannot. Not between begin() and finish().
  bool setSpace(sk_sp<SkColorSpace> space);

  ~GpuBackend();
  GpuBackend(const GpuBackend &) = delete;
  GpuBackend &operator=(const GpuBackend &) = delete;

  GpuDevice &device() { return *device_; }
  const std::shared_ptr<GpuDevice> &sharedDevice() const { return device_; }

  // What WindowMemory::maker holds for the buffers this samples.
  const void *maker() const { return device_->maker(); }

  // Whether passes present through this, which close() ends.
  bool presenting() const { return display_ != nullptr; }

  // The output's size in pixels, which the screen must keep for this to present.
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }

  // Captures `area` of the output, painted by `paint` as Scene::paintWorkspace or paintHidden
  // paints a workspace, into an independent GPU image. Submits the copy before any subsequent pass
  // can release the sampled client buffers.
  // No CPU readback or GPU wait. Allocation failure skips the optional transition; failed is
  // set on recording/submission failure, which requires the usual CPU fallback.
  sk_sp<SkImage> snapshotWorkspace(const std::function<void(SkCanvas &)> &paint,
                                   const Rectangle &area, bool &failed);

  // Draws `area` of `scene` as `still` says, over nothing, and starts reading it back as `info`
  // says, which has the area's size and the space it is drawn in. `read` is given the pixels once
  // the GPU has finished, as VulkanContext::startReadingPixels says; until then nothing waits.
  // False if it could not be drawn, and then `read` is never called.
  bool readStill(Scene &scene, const Rectangle &area, const Scene::Still &still,
                 const SkImageInfo &info, drawing::VulkanContext::Read read);

  // Starts the thread that waits for presents, which resumes the coroutine awaiting shown() on
  // `executor`.
  bool start(desktop::base::Executor &executor);

  // The next swapchain image's canvas, with what that image missed damaged in `scene`, or null if
  // none was acquired: with `busy` set when every image is shown or queued, and so one comes free
  // when a present reaches the screen, and clear on failure. Never waits. What `scene` had damaged
  // before is what the other images will miss.
  SkCanvas *begin(Scene &scene, bool &busy);

  // Queues the image begin() returned to be shown, and returns its present ID, or zero if it could
  // not be presented.
  uint64_t finish();

  // Queues `scanout` to be shown as it is, in place of a composed image, and returns its present
  // ID, which shown() reports as it does finish()'s. Every swapchain image then misses what the
  // screen showed, so the next begin() redraws each in full. The buffer is kept until a later
  // present has replaced it on the screen. One the display will not show is reported shown all the
  // same, leaving the screen as it was, and is marked refused, which takeRefused() says.
  uint64_t scan(std::shared_ptr<Scanout> scanout);

  // Whether the display refused a buffer scan() queued, since the last call: what the screen shows
  // is then older than the passes answered, and the caller composes it again.
  bool takeRefused();

  // Resumes once a present has reached the screen since the last resume, with the highest present
  // ID on the screen. Resumes with zero once presents will not reach it: after close(), or when a
  // present failed, which failed() then says. One coroutine awaits this at a time.
  struct Shown {
    explicit Shown(GpuBackend &backend) : backend(backend), woken(*backend.executor_) {}
    GpuBackend &backend;
    desktop::base::Delivery<bool> woken;
    bool await_ready() const;
    bool await_suspend(std::coroutine_handle<> handle);
    uint64_t await_resume();
  };
  Shown shown() { return Shown(*this); }

  // Whether a present failed, which ends presenting.
  bool failed() const;

  // When the waiting thread saw the newest present reach the screen, in microseconds on the
  // monotonic clock, or zero before any has. The flip completes at a refresh, so this is a refresh
  // plus the thread's latency.
  uint64_t shownAt() const;

  // What the output's display holds in GPU memory, as drawing::VulkanDisplay::memory gives it, and
  // its trims, as VulkanDisplay's; nothing once closed. See services/windows.md, GPU memory.
  drawing::VulkanDisplay::Memory memory() const;
  void trim(std::chrono::milliseconds unused);
  void freeUnused();

  // How long the GPU took to draw the newest frame that has finished, in microseconds, or zero
  // where the device cannot time its work or no frame finished since the last call. Runs Graphite's
  // callbacks, so it is called on the executor.
  uint32_t collectGpuMicroseconds();

  // Stops presenting, after waiting for the GPU and ending the waiting thread. Presents still
  // queued are never reported as shown, and the caller answers what they carried.
  void close();

private:
  GpuBackend() = default;

  std::shared_ptr<GpuDevice> device_;
  // The display's identifier for the output.
  uint32_t output_ = 0;
  std::unique_ptr<drawing::VulkanDisplay> display_;

  // What each swapchain image missed, by its surface.
  ImageAges ages_;

  uint64_t framesFinished_ = 0;
  uint32_t width_ = 0;
  uint32_t height_ = 0;
  uint32_t cameraRows_ = 0;

  // A present the thread sees to: a swapchain image's, by the display's present ID, or a buffer
  // shown as it is. `id` is this backend's, in one sequence for both.
  struct Present {
    uint64_t id = 0;
    uint64_t swapchain = 0;
    std::shared_ptr<Scanout> scanout;
  };

  // The waiting thread's state, guarded by lock_. The thread waits for the presents in waiting_ in
  // order, raising shown_ and noting when in shownAt_; the executor has been told of everything up
  // to delivered_. parked_ wakes the coroutine awaiting shown() on executor_. onScreen_ keeps the
  // buffer shown as it is, if one is, until a later present replaces it.
  static void *wait(void *backend);
  void stopWaiting();
  mutable pthread_mutex_t lock_ = PTHREAD_MUTEX_INITIALIZER;
  pthread_cond_t queued_ = PTHREAD_COND_INITIALIZER;
  pthread_t thread_{};
  bool started_ = false;
  bool stopping_ = false;
  bool failed_ = false;
  std::deque<Present> waiting_;
  uint64_t nextPresent_ = 0;
  std::shared_ptr<Scanout> onScreen_;
  bool refused_ = false;
  uint64_t shown_ = 0;
  uint64_t shownAt_ = 0;
  mutable uint64_t delivered_ = 0;
  mutable std::optional<desktop::base::Delivery<bool>::Sender> parked_;
  desktop::base::Executor *executor_ = nullptr;

  // Resumes the parked coroutine, with lock_ held.
  void wakeParked() const;
};
} // namespace desktop::compositor
