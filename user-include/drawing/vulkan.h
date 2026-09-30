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
class VulkanSharedImage;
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

  // How Graphite draws anti-aliased paths.
  enum class Paths {
    // With multisampling, Graphite's default. A pass that draws a path renders its whole target
    // multisampled.
    kMultisampled,
    // From an atlas the paths are drawn into, which suits a few small paths on a large target, as
    // the compositor's icons are.
    kAtlas,
  };

  // Null when there is no Vulkan device Skia can use, with `why` saying what was missing.
  static std::unique_ptr<VulkanContext> create(std::string &why, Use use = Use::kOffscreen,
                                               Paths paths = Paths::kMultisampled);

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

  // An image another process can map and write while Graphite samples it, wrapped for `recorder`.
  // Null, with `why`, where the device cannot export memory or sample such an image.
  std::unique_ptr<VulkanSharedImage> makeSharedImage(skgpu::graphite::Recorder &recorder,
                                                     SkISize size, std::string &why);

private:
  friend class VulkanDisplay;

  VulkanContext(std::unique_ptr<VulkanDevice> device,
                std::unique_ptr<skgpu::graphite::Context> graphite);

  // Declared first so it is destroyed last: the Graphite context uses the device until it is gone.
  std::unique_ptr<VulkanDevice> device_;
  std::unique_ptr<skgpu::graphite::Context> graphite_;
};

// A buffer the CPU writes and the GPU samples in place: a linear B8G8R8A8 image in host-visible
// memory, cached and snooped system memory where the device has it, whose memory can be exported
// to another process. See library/drawing/README.md.
//
// Writes are seen by work submitted after them, since a submission makes earlier host writes
// visible. Writes made while a submission that samples the image runs may or may not be seen by
// it.
class Export VulkanSharedImage {
public:
  SkISize size() const { return size_; }

  // Bytes between rows, from the start of the memory.
  uint32_t rowBytes() const { return rowBytes_; }

  // The memory's size, which may exceed rowBytes() times the height.
  uint64_t memorySize() const { return memorySize_; }

  // A descriptor standing for the memory, which the caller closes: on DesktopOS, one libgpu's
  // desktop_gpu_resource_import opens. -1 if it cannot be exported.
  int exportMemory();

  // The image for drawing with Graphite. The Vulkan image and its memory last until Graphite has
  // released this and finished everything submitted that samples it.
  const sk_sp<SkImage> &image() const { return image_; }

  struct Owned;

private:
  friend class VulkanContext;
  VulkanSharedImage() = default;

  SkISize size_;
  uint32_t rowBytes_ = 0;
  uint64_t memorySize_ = 0;
  sk_sp<SkImage> image_;

  // The Vulkan objects, which Graphite frees once image_ is released and unused. Borrowed.
  Owned *owned_ = nullptr;
};

// The screen, taken through VK_KHR_display: a swapchain of images the display's size, each drawn as
// a Graphite surface and presented in turn, first in first out at the display's rate.
//
// A frame is acquire(), drawing on the surface it returns, then present(). Drawing is recorded on
// recorder(), which belongs to the display, and present() runs it. With the DesktopOS window-system
// code, present() returns once the image is on the screen. Taking the display shows nothing else
// until a CPU flush of the Display service flips back. See library/drawing/README.md.
//
// An image drawn through recorder() that is not on the GPU, such as a cached raster glyph, is
// uploaded the first time it is drawn and the upload drawn from then on, so it must not change
// afterwards. Draw changing pixels from a texture, such as a VulkanSharedImage.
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
