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
#include <base/delivery.h>
#include <base/executor.h>
#include <coroutine>
#include <deque>
#include <memory>
#include <optional>
#include <pthread.h>
#include <string>
#include <vector>

struct desktop_gpu;

namespace desktop::drawing {
class VulkanContext;
class VulkanDisplay;
} // namespace desktop::drawing

namespace desktop::compositor {

// The Scene drawn with Graphite into the display's swapchain images, and window buffers the GPU
// samples in place. See services/windows.md, Backends.
//
// A pass is begin(), Scene::composite on the canvas it returns, then finish(), which queues the
// image and returns its present ID without waiting for it to be shown. Each image is redrawn where
// it differs from the last one presented, so a pass draws its own damage and whatever the image
// missed since it was last drawn.
//
// A thread of this backend's waits for each present to reach the screen, and the executor learns of
// it by awaiting shown(). That is when a pass's commits may be answered, since until then a buffer
// they replaced may still be sampled.
//
// close() stops presenting and keeps everything else: buffers already made stay valid for their
// clients, and their raster images let the CPU path draw them.
class GpuBackend {
public:
  // Null, with `why`, where no GPU speaks the AMD native protocol, there is no Vulkan display, or
  // the display is not `width` by `height`.
  static std::unique_ptr<GpuBackend> open(uint32_t width, uint32_t height, std::string &why);

  ~GpuBackend();
  GpuBackend(const GpuBackend &) = delete;
  GpuBackend &operator=(const GpuBackend &) = delete;

  const std::string &deviceName() const;

  // Whether passes present through this, which close() ends.
  bool presenting() const { return display_ != nullptr; }

  // The display's size in pixels, which the screen must keep for this to present.
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }

  // A buffer the client maps and the GPU samples, which the CPU can also read.
  std::optional<WindowMemory> make(uint32_t width, uint32_t height, bool translucent,
                                   std::string &why);

  // A buffer the client drew on the GPU, given by a channel to its GpuResource, which the GPU
  // samples in place: only in a layout without compression metadata, linear or one the display can
  // scan out, and only if the layout fits in the memory, as the driver gives its size. Nothing,
  // with `why` and the error Window.attach answers, otherwise.
  std::optional<WindowMemory> attach(desktop::base::Channel resource, const GpuLayout &layout,
                                     std::string &why, desktop::SystemCallError &error);

  // Captures the current workspace (including an interrupted slide) into an independent GPU
  // image. Submits the copy before any subsequent pass can release the sampled client buffers.
  // No CPU readback or GPU wait. Allocation failure skips the optional transition; failed is
  // set on recording/submission failure, which requires the usual CPU fallback.
  sk_sp<SkImage> snapshotWorkspace(Scene &scene, const Rectangle &area, bool &failed);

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

  // How long the GPU took to draw the newest frame that has finished, in microseconds, or zero
  // where the device cannot time its work or no frame finished since the last call. Runs Graphite's
  // callbacks, so it is called on the executor.
  uint32_t collectGpuMicroseconds();

  // Stops presenting, after waiting for the GPU and ending the waiting thread. Presents still
  // queued are never reported as shown, and the caller answers what they carried.
  void close();

private:
  GpuBackend() = default;

  desktop_gpu *gpu_ = nullptr;
  std::unique_ptr<drawing::VulkanContext> context_;
  std::unique_ptr<drawing::VulkanDisplay> display_;

  // What each swapchain image missed, by its surface.
  ImageAges ages_;

  uint64_t framesFinished_ = 0;
  uint32_t width_ = 0;
  uint32_t height_ = 0;

  // The waiting thread's state, guarded by lock_. The thread waits for the presents in waiting_ in
  // order, raising shown_ and noting when in shownAt_; the executor has been told of everything up
  // to delivered_. parked_ wakes the coroutine awaiting shown() on executor_.
  static void *wait(void *backend);
  void stopWaiting();
  mutable pthread_mutex_t lock_ = PTHREAD_MUTEX_INITIALIZER;
  pthread_cond_t queued_ = PTHREAD_COND_INITIALIZER;
  pthread_t thread_{};
  bool started_ = false;
  bool stopping_ = false;
  bool failed_ = false;
  std::deque<uint64_t> waiting_;
  uint64_t shown_ = 0;
  uint64_t shownAt_ = 0;
  mutable uint64_t delivered_ = 0;
  mutable std::optional<desktop::base::Delivery<bool>::Sender> parked_;
  desktop::base::Executor *executor_ = nullptr;

  // Resumes the parked coroutine, with lock_ held.
  void wakeParked() const;
};
} // namespace desktop::compositor
