/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Composing on the GPU
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "ages.h"
#include "buffers.h"
#include "scene.h"
#include <memory>
#include <string>
#include <vector>

struct desktop_gpu;

namespace desktop::drawing {
class VulkanContext;
class VulkanDisplay;
} // namespace desktop::drawing

namespace desktop::compositor {

// The Scene drawn with Graphite into the display's swapchain images, and window buffers the GPU
// samples in place. See services/gpu-composition-proposal.md.
//
// A pass is begin(), Scene::composite on the canvas it returns, then finish(), which presents and
// returns once the image is on the screen. Each image is redrawn where it differs from the last
// one presented, so a pass draws its own damage and whatever the image missed since it was last
// drawn.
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
  std::optional<WindowMemory> make(uint32_t width, uint32_t height, std::string &why);

  // The next swapchain image's canvas, with what that image missed damaged in `scene`, or null if
  // no image could be acquired. What `scene` had damaged before is what the other images will miss.
  SkCanvas *begin(Scene &scene);

  // Presents the image begin() returned and returns once it is on the screen. False if it could not
  // be presented or shown.
  bool finish();

  // How long the GPU took to draw the image the last finish() presented, in microseconds, or zero
  // where the device cannot time its work.
  uint32_t lastGpuMicroseconds() const { return lastGpu_; }

  // Stops presenting, after waiting for the GPU.
  void close();

private:
  GpuBackend() = default;

  desktop_gpu *gpu_ = nullptr;
  std::unique_ptr<drawing::VulkanContext> context_;
  std::unique_ptr<drawing::VulkanDisplay> display_;

  // What each swapchain image missed, by its surface.
  ImageAges ages_;

  uint64_t framesFinished_ = 0;
  uint32_t lastGpu_ = 0;
  uint32_t width_ = 0;
  uint32_t height_ = 0;
};
} // namespace desktop::compositor
