#pragma once
#include "include/core/SkPixmap.h"
#include "include/core/SkSurface.h"
#include "include/gpu/graphite/Context.h"
#include "include/gpu/graphite/Recorder.h"
#include <desktop/export.h>
#include <memory>
#include <string>

namespace desktop::drawing {
class VulkanDevice;
struct VulkanSwapchain;

// A Vulkan device and a Skia Graphite context drawing on it, offscreen or, through VulkanDisplay,
// on the screen.
//
// The Vulkan loader is opened when this is created, so a program that draws only on the CPU never
// loads it. Graphite surfaces come from a recorder made by graphite(); a recording is snapped from
// the recorder and inserted into the context before it runs. See library/drawing/README.md.
//
// Not thread-safe: use a context and its recorders from one thread.
class Export VulkanContext {
public:
  enum class Use {
    kOffscreen,
    // Also enables VK_KHR_display and swapchains where the loader and device offer them, and
    // prefers a device with a display, so that VulkanDisplay::open can take the screen.
    kDisplay,
  };

  // Null when there is no Vulkan device Skia can use, with `why` saying what was missing.
  static std::unique_ptr<VulkanContext> create(std::string &why, Use use = Use::kOffscreen);

  ~VulkanContext();
  VulkanContext(const VulkanContext &) = delete;
  VulkanContext &operator=(const VulkanContext &) = delete;

  skgpu::graphite::Context &graphite() { return *graphite_; }

  // The physical device's name, as Vulkan reports it.
  const std::string &deviceName() const;

  // Runs everything recorded on `recorder`, then copies the surface into `into`, which must match
  // its dimensions, waiting for the GPU to finish. For tests and measurements: a synchronous
  // readback is not a presentation path.
  bool readPixels(skgpu::graphite::Recorder &recorder, SkSurface &surface, const SkPixmap &into);

private:
  friend class VulkanDisplay;

  VulkanContext(std::unique_ptr<VulkanDevice> device,
                std::unique_ptr<skgpu::graphite::Context> graphite);

  // Declared first so it is destroyed last: the Graphite context uses the device until it is gone.
  std::unique_ptr<VulkanDevice> device_;
  std::unique_ptr<skgpu::graphite::Context> graphite_;
};

// The screen, taken through VK_KHR_display: a swapchain of images the display's size, each drawn as
// a Graphite surface and presented in turn, first in first out at the display's rate.
//
// A frame is acquire(), drawing on the surface it returns, then present(). Drawing is recorded on
// recorder(), which belongs to the display, and present() runs it. With the DesktopOS window-system
// code, present() returns once the image is on the screen. Taking the display shows nothing else
// until a CPU flush of the Display service flips back. See library/drawing/README.md.
//
// Not thread-safe, and must be destroyed before its context.
class Export VulkanDisplay {
public:
  // Null, with `why` saying what was missing, when the context was not created for the display or
  // there is no display to present to.
  static std::unique_ptr<VulkanDisplay> open(VulkanContext &context, std::string &why);

  ~VulkanDisplay();
  VulkanDisplay(const VulkanDisplay &) = delete;
  VulkanDisplay &operator=(const VulkanDisplay &) = delete;

  SkISize size() const { return size_; }

  // How many images the swapchain has.
  uint32_t imageCount() const;

  skgpu::graphite::Recorder &recorder() { return *recorder_; }

  // The next image, as a surface to draw on through recorder(). Its contents are undefined. Null
  // if no image could be acquired, or if one is already acquired and not yet presented.
  SkSurface *acquire();

  // Runs everything recorded since acquire(), then presents the image. False on failure, after
  // which the image is no longer acquired either way.
  bool present();

  // Whether the device can time a frame's drawing on the GPU.
  bool timesFrames() const;

  // The frames whose drawing has finished on the GPU, and how long the last of them took there in
  // nanoseconds: from the start of its commands to their end, not counting waits before them. The
  // time is zero where timesFrames() is false. A frame is counted once present() or a later call
  // learns it has finished; with the DesktopOS window-system code, that is by the time its own
  // present() returns.
  struct FinishedFrames {
    uint64_t count = 0;
    uint64_t lastGpuNanoseconds = 0;
  };
  FinishedFrames finishedFrames() const;

private:
  VulkanDisplay(VulkanContext &context, SkISize size);

  VulkanContext &context_;
  SkISize size_;
  std::unique_ptr<skgpu::graphite::Recorder> recorder_;
  std::unique_ptr<VulkanSwapchain> swapchain_;
};
} // namespace desktop::drawing
