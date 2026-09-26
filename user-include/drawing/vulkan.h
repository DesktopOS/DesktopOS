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

// A Vulkan device and a Skia Graphite context drawing on it, offscreen.
//
// The Vulkan loader is opened when this is created, so a program that draws only on the CPU never
// loads it. Graphite surfaces come from a recorder made by graphite(); a recording is snapped from
// the recorder and inserted into the context before it runs. See library/drawing/README.md.
//
// Not thread-safe: use a context and its recorders from one thread.
class Export VulkanContext {
public:
  // Null when there is no Vulkan device Skia can use, with `why` saying what was missing.
  static std::unique_ptr<VulkanContext> create(std::string &why);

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
  VulkanContext(std::unique_ptr<VulkanDevice> device,
                std::unique_ptr<skgpu::graphite::Context> graphite);

  // Declared first so it is destroyed last: the Graphite context uses the device until it is gone.
  std::unique_ptr<VulkanDevice> device_;
  std::unique_ptr<skgpu::graphite::Context> graphite_;
};
} // namespace desktop::drawing
