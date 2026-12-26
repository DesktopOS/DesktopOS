#pragma once
#include "include/core/SkColorSpace.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkSurface.h"
#include "include/gpu/graphite/Context.h"
#include "include/gpu/graphite/Recorder.h"
#include <chrono>
#include <cstdint>
#include <desktop/export.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace desktop::drawing {
class VulkanDevice;
class VulkanSharedImage;
class VulkanUploads;
struct VulkanSwapchain;

// What Graphite keeps in GPU memory for a context or a recorder, in bytes. `kept` is its resources
// counted against the budget, in use or not: textures drawn into, such as layers and snapshots,
// and buffers of vertices, uniforms and uploads. `unused` is the part of that nothing uses, which a
// trim frees. Textures that are wrapped rather than made, such as a swapchain's images and shared
// images, are not counted.
struct GraphiteMemory {
  uint64_t kept = 0;
  uint64_t unused = 0;
  uint64_t budget = 0;
};

// What an image's texels hold: four bytes a pixel, BGRA; or for a plane of video samples, one or
// two channels of eight or sixteen bits each, unsigned and normalized.
enum class Texels { kPixels, kOne8, kTwo8, kOne16, kTwo16 };

// How an image another process drew lies in its memory, as that process describes it: B8G8R8A8
// pixels, or A2R10G10B10 with `tenBits`, or a plane of video samples as `texels` says, `rowBytes`
// apart from `offset`, in the layout a DRM format modifier names, and that layout's memory planes
// after the pixels, as many as the modifier has: none for linear and plain tiles, and the
// compression metadata of a layout with DCC.
struct VulkanImageLayout {
  struct Plane {
    uint32_t offset = 0;
    uint32_t rowPitch = 0;
  };

  SkISize size;
  uint32_t rowBytes = 0;
  uint32_t offset = 0;
  uint64_t modifier = 0;
  std::vector<Plane> planes;
  bool tenBits = false;
  Texels texels = Texels::kPixels;
};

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

  // How much Graphite keeps for the context and for each recorder made with recorderOptions(): past
  // it, what nothing uses goes, least recently used first. What is in use may exceed it. A
  // display's recorder has its own; see VulkanDisplay::budget. Chromium's figure for a machine with
  // less than 4 GB; Skia's default is 256 MB.
  static constexpr uint64_t kBudget = 96 * 1024 * 1024;

  // Null when there is no Vulkan device Skia can use, with `why` saying what was missing.
  static std::unique_ptr<VulkanContext> create(std::string &why, Use use = Use::kOffscreen,
                                               Paths paths = Paths::kMultisampled);

  ~VulkanContext();
  VulkanContext(const VulkanContext &) = delete;
  VulkanContext &operator=(const VulkanContext &) = delete;

  skgpu::graphite::Context &graphite() { return *graphite_; }

  // Options for a recorder of this context's with the budget above.
  static skgpu::graphite::RecorderOptions recorderOptions();

  // What the context keeps, apart from its recorders'.
  GraphiteMemory memory() const;

  // Frees what the context keeps that nothing has used for `unused`. Its recorders keep their own;
  // see VulkanDisplay::trim, and Recorder::performDeferredCleanup for another recorder.
  void trim(std::chrono::milliseconds unused);

  // Frees everything the context keeps that nothing uses now.
  void freeUnused();

  // The physical device's name, as Vulkan reports it.
  const std::string &deviceName() const;

  // Runs everything recorded on `recorder`, then copies the surface into `into`, which must match
  // its dimensions, waiting for the GPU to finish. For screenshots, tests and measurements: a
  // synchronous readback is not a presentation path.
  bool readPixels(skgpu::graphite::Recorder &recorder, SkSurface &surface, const SkPixmap &into);

  // The same without waiting. `read` is called once, with the pixels as `info` says, which last as
  // long as the call, or with null if they could not be read: from checkFinished() after the GPU
  // has finished, from another call that learns what it finished, or as the context is destroyed.
  // False, and `read` is never called, if the GPU could not be given the work.
  using Read = std::function<void(const SkPixmap *pixels)>;
  bool startReadingPixels(skgpu::graphite::Recorder &recorder, SkSurface &surface,
                          const SkImageInfo &info, Read read);

  // Learns which work the GPU has finished and lets go of what that work held. Never waits.
  void checkFinished();

  // An image of `holds` another process can map and write while Graphite samples it, wrapped for
  // `recorder`. Of pixels, sampled alpha is one unless `premultiplied`, when the stored alpha is
  // used and the color is premultiplied by it; of samples, it is opaque. Null, with `why`, where
  // the device cannot export memory or sample such an image.
  std::unique_ptr<VulkanSharedImage> makeSharedImage(skgpu::graphite::Recorder &recorder,
                                                     SkISize size, std::string &why,
                                                     bool premultiplied = false,
                                                     Texels holds = Texels::kPixels);

  // An image another process drew, for sampling with Graphite on `recorder`: its memory is the
  // dma-buf `descriptor` stands for, on DesktopOS a descriptor libgpu's desktop_gpu_resource_export
  // gives, of `available` bytes as the memory's driver reports them. The descriptor is this
  // context's on success, and stays the caller's otherwise. Sampled alpha is one unless
  // `premultiplied`, when the stored alpha is used and the color is premultiplied by it, as for
  // makeSharedImage; a ten-bit image's two bits of alpha are never used, and a plane of samples is
  // opaque. Null, with `why`, where the device cannot import an image, cannot sample the layout, or
  // the layout does not fit in the memory.
  //
  // The producer may go on writing the image. A sample sees what was written by work that finished
  // before the submission sampling it, once the producer has left the image in a layout another
  // device can read, as Vulkan's present layout is: until then a layout with compression metadata
  // may hold fast clears, which the producer resolves on that transition, and the image is never
  // written here. See library/drawing/README.md.
  sk_sp<SkImage> importImage(skgpu::graphite::Recorder &recorder, int descriptor,
                             const VulkanImageLayout &layout, uint64_t available, std::string &why,
                             bool premultiplied = false);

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

// One output of the display, taken through VK_KHR_display: a swapchain of images its size, each
// drawn as a Graphite surface and presented in turn, first in first out at its rate. A context can
// open one for each lit output.
//
// A frame is acquire(), drawing on the surface it returns, then present(). Drawing is recorded on
// recorder(), which belongs to the display, and present() runs it and queues the image, returning
// without waiting for it to be shown. An acquire waits while every other image is shown or queued
// to be. Where the device offers VK_KHR_present_wait, each present has an ID, and waitForPresent
// says when it is on the screen. Taking the display shows nothing else until a CPU flush of the
// Display service flips back. See library/drawing/README.md.
//
// An image drawn through recorder() that is not on the GPU, such as a cached raster glyph, is
// uploaded the first time it is drawn and the upload drawn from then on, so it must not change
// afterwards. Draw changing pixels from a texture, such as a VulkanSharedImage. An upload lasts
// while anything besides the display holds its image: trim() lets go of the rest, and past 64 MB
// of uploads the least recently drawn go at once.
//
// Graphite keeps what it drew with for reuse, up to the display's budget(), until trim() or
// freeUnused() frees it. A program that draws now and then should trim a few seconds
// after drawing, and free the rest when memory is short; see library/drawing/README.md.
//
// Not thread-safe, and must be destroyed before its context.
class Export VulkanDisplay {
public:
  // The output whose connector is `connector`, as Display.outputs names it, or with none the first
  // lit, at the mode it is lit at. Null, with `why` saying what was missing, when the context was
  // not created for the display or that output is not lit. Its images are drawn in `space`, sRGB
  // if null, so Skia converts what is drawn on them into it; with `tenBits`, they have ten bits a
  // channel where the display offers that (A2R10G10B10), and eight otherwise.
  static std::unique_ptr<VulkanDisplay> open(VulkanContext &context, const std::string &connector,
                                             std::string &why, sk_sp<SkColorSpace> space = nullptr,
                                             bool tenBits = false);

  ~VulkanDisplay();
  VulkanDisplay(const VulkanDisplay &) = delete;
  VulkanDisplay &operator=(const VulkanDisplay &) = delete;

  SkISize size() const { return size_; }

  // How much Graphite keeps for the recorder of a display `size` big: past it, what nothing uses
  // goes, least recently used first. Four of its images' worth, and at least 32 MB: what a frame
  // draws into besides its image, such as a translucent window's layer or a workspace snapshot, is
  // mostly the output's size, so what it needs follows the output's area.
  static uint64_t budget(SkISize size);

  // Whether its images have ten bits a channel, and the space they are drawn in.
  bool tenBits() const { return tenBits_; }
  const sk_sp<SkColorSpace> &space() const { return space_; }

  // Draws its images in `space`, sRGB if null, from the next acquire() on, as when the display is
  // to show the same numbers as other colors. What they hold is as it was drawn, and their surfaces
  // are new ones. False, changing nothing, while one is acquired or where Graphite could not.
  bool setSpace(sk_sp<SkColorSpace> space);

  // How many images the swapchain has.
  uint32_t imageCount() const;

  skgpu::graphite::Recorder &recorder() { return *recorder_; }

  // The next image, as a surface to draw on through recorder(). Its contents are what was last
  // drawn on it, or undefined for an image not drawn before. Null if no image could be acquired, or
  // if one is already acquired and not yet presented. With `wait` false it does not wait for an
  // image to come free, and `busy`, if given, is set when none was.
  SkSurface *acquire(bool wait = true, bool *busy = nullptr);

  // Runs everything recorded since acquire(), then queues the image to be shown. False on failure,
  // after which the image is no longer acquired either way.
  bool present();

  // Whether the device can say when a present is on the screen: VK_KHR_present_wait.
  bool waitsForPresents() const;

  // The last present's ID, counted from 1, or zero where the device cannot wait for presents.
  uint64_t lastPresent() const;

  // Waits up to `timeout` nanoseconds (UINT64_MAX for as long as it takes) for the present with
  // this ID, and every one before it, to be on the screen. kFailed where it will never be, as after
  // a present failed, or where the device cannot wait for presents. May be called from another
  // thread while this display is otherwise in use; the DesktopOS window-system code supports it.
  enum class Wait { kShown, kTimedOut, kFailed };
  Wait waitForPresent(uint64_t id, uint64_t timeout) const;

  // Runs Graphite's callbacks for work the GPU has finished, which updates finishedFrames().
  void checkFinished();

  // What the display holds in GPU memory, in bytes: its swapchain's images (their pixels, without
  // the driver's rounding), what its recorder keeps, and of that the images it uploaded and keeps.
  struct Memory {
    uint64_t swapchain = 0;
    GraphiteMemory recorder;
    uint64_t uploads = 0;
    uint32_t uploadCount = 0;
  };
  Memory memory() const;

  // Frees what the recorder keeps that nothing has used for `unused`, and the uploads of images
  // nothing besides the display holds. What the recorder's atlases hold stays.
  void trim(std::chrono::milliseconds unused);

  // Frees everything the recorder keeps that nothing uses now, its atlases' textures and glyphs
  // included, and every upload; later frames make again what they draw with.
  void freeUnused();

  // Whether the device can time a frame's drawing on the GPU.
  bool timesFrames() const;

  // The frames whose drawing has finished on the GPU, and how long the last of them took there in
  // nanoseconds: from the start of its commands to their end, not counting waits before them. The
  // time is zero where timesFrames() is false. A frame is counted once present(), checkFinished()
  // or another call into Graphite learns it has finished, which is by the time it is on the screen
  // if checkFinished() is called after waitForPresent().
  struct FinishedFrames {
    uint64_t count = 0;
    uint64_t lastGpuNanoseconds = 0;
  };
  FinishedFrames finishedFrames() const;

private:
  VulkanDisplay(VulkanContext &context, SkISize size);

  VulkanContext &context_;
  SkISize size_;
  bool tenBits_ = false;
  sk_sp<SkColorSpace> space_;
  std::unique_ptr<skgpu::graphite::Recorder> recorder_;
  // The recorder's image provider, which the recorder keeps.
  VulkanUploads *uploads_ = nullptr;
  std::unique_ptr<VulkanSwapchain> swapchain_;
};
} // namespace desktop::drawing
