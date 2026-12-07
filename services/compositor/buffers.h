/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What window buffers are made of
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <base/channel.h>
#include <base/pageset.h>
#include <base/vmar.h>
#include <cstdint>
#include <drawing/raster.h>
#include <memory>
#include <optional>
#include <string>
#include <unistd.h>
#include <vector>

#include "samples.h"

namespace desktop::compositor {

// A window buffer the display can show as it is, in place of a composed screen; the GPU backend
// makes and presents these. See services/windows.md, Showing a buffer as it is.
struct Scanout;

// A copy of a buffer that the GPU composing now cannot sample; see Mirror below.
struct Mirror;

// A buffer the client drew on the GPU as Window.attach gave it, kept so a GPU device opened later
// can import it again; see GpuSource below.
struct GpuSource;

// What one output draws; see scene.h.
class Scene;

// The memory behind one window buffer: the pages its client maps and draws into, and the images
// the Scene draws it with. See Window.acquire in window.capnp. A buffer the client drew on the GPU
// (Window.attach) has neither pages nor a raster image, only a texture.
struct WindowMemory {
  // Duplicated to the client, which maps them writable. At least `stride` times the height.
  desktop::base::Pageset pages;
  uint32_t stride = 0;

  // Whether the compositor pays for the pages, which lets it pass the charge to the client the
  // buffer is for: pages it made itself, and system memory the AMD GPU driver allocated for its GPU
  // context, which the driver charges to it (see drivers/gpu.md).
  bool charged = false;

  // Whether the pixels are premultiplied 0xAARRGGBB, which the Scene blends over what is beneath,
  // rather than opaque. See PixelFormat in window.capnp.
  bool translucent = false;

  // Whatever keeps the images valid, such as the compositor's own mapping of the pages. Before the
  // images, so it is destroyed after them, and after the pages, so it goes before them.
  std::shared_ptr<void> keep;

  // The pages read in place by the CPU, which every buffer in pages has, and by the GPU, which a
  // buffer made for the GPU or drawn on it has.
  sk_sp<SkImage> raster;
  sk_sp<SkImage> texture;

  // The GPU backend that made `texture`, which only that backend samples (GpuBackend::maker).
  const void *maker = nullptr;

  // For a buffer drawn on the GPU, opaque, the display's size and in a layout it can show: what
  // lets the display show it in place of a composed screen. Null otherwise.
  std::shared_ptr<Scanout> scanout;

  // Made by the Screen while it composes on a GPU that cannot sample `texture`, and kept with the
  // buffer, since a client takes turns between its buffers. Mutable, since the buffer is the
  // client's and only this is the compositor's to change as it draws.
  mutable std::shared_ptr<Mirror> mirror;

  // For a buffer the client drew on the GPU: what it was attached from, and its import into the
  // device the Screen composes on now where that is not the one that made `texture`, as after the
  // compositor falls back to the CPU and opens another device to compose on the GPU again. Made
  // the first time that device draws it, and tried once there (`reimportTried`), so a buffer whose
  // client's context has gone is not tried at every pass. Mutable, as `mirror` is.
  std::shared_ptr<GpuSource> source;
  mutable std::shared_ptr<WindowMemory> reimported;
  mutable std::weak_ptr<void> reimportTried;

  // The image last drawn from it in a window's color space (WindowService::sceneBuffer), the image
  // it was made from and the space, kept so a raster image is not uploaded again at every commit.
  // It reads the pages in place (drawing::reinterpretInPlace), as `raster` does, so what the client
  // draws into them later shows. It shares the storage of the image it was made from, which may be
  // a mirror's texture rather than this buffer's own, so it holds what kept that valid
  // (Drawn::keep) as well; before it, so that goes after it: a mirror replaced can take the GPU
  // device that made it, and the image freed after its device would free its texture in a device
  // already destroyed.
  mutable std::shared_ptr<void> describedKeep;
  mutable sk_sp<SkImage> described;
  mutable uint32_t describedFrom = 0;
  mutable sk_sp<SkColorSpace> describedSpace;

  // For a buffer of video samples rather than pixels (PixelFormat nv12 or p010): how they become
  // colors, the luma plane's size, and the chroma plane, half as wide and high, and its stride;
  // `pages` and `stride` are the luma plane's, and `lumaAt` and `chromaAt` where the compositor
  // maps them. `texture`, where the GPU made it, samples the planes and converts them as it does;
  // the CPU draws `raster`, which pixelsOf() makes them into. One attached has no pages, and only
  // the texture. See services/windows.md, Buffers of video samples.
  std::optional<Samples> samples;
  uint32_t width = 0;
  uint32_t height = 0;
  desktop::base::Pageset chroma;
  uint32_t chromaStride = 0;
  const uint8_t *lumaAt = nullptr;
  const uint8_t *chromaAt = nullptr;

  // The pixels pixelsOf() made a buffer of samples into, made the first time the CPU draws it.
  mutable std::shared_ptr<std::vector<uint32_t>> converted;
};

// The pixels the CPU draws a buffer with: its raster image, or, for a buffer of video samples, an
// image of them made into pixels, made again from the planes at each call, which is each commit.
// Null where there are none.
inline sk_sp<SkImage> pixelsOf(const WindowMemory &memory) {
  if (!memory.samples) {
    return memory.raster;
  }
  if (!memory.lumaAt || !memory.chromaAt) {
    return nullptr;
  }
  auto pixels = static_cast<size_t>(memory.width) * memory.height;
  if (!memory.converted || (memory.converted->size() != pixels)) {
    try {
      memory.converted = std::make_shared<std::vector<uint32_t>>(pixels);
    } catch (const std::bad_alloc &) {
      memory.converted.reset();
      return nullptr;
    }
  }
  auto stride = memory.width * static_cast<uint32_t>(sizeof(uint32_t));
  convertSamples(*memory.samples, memory.lumaAt, memory.stride, memory.chromaAt,
                 memory.chromaStride, memory.width, memory.height, memory.converted->data(),
                 stride);
  return desktop::drawing::borrowRaster(
      {memory.converted->data(), memory.width, memory.height, stride, false});
}

// A copy, made by the GPU backend composing now, of a buffer with pages that backend cannot sample:
// one made on the CPU, or by a backend before it. The compositor copies the pages into it before a
// pass draws, once the buffer has changed, which is when its window commits it. See
// services/windows.md, Backends.
struct Mirror {
  // The buffer's pages, as the CPU reads them, and what keeps them mapped.
  std::shared_ptr<void> sourceKeep;
  sk_sp<SkImage> source;

  // The copy.
  WindowMemory memory;

  // Whether the pages have changed since they were copied.
  bool stale = true;
};

// What the Scene draws a buffer with: the image, and what keeps it valid.
struct Drawn {
  sk_sp<SkImage> image;
  std::shared_ptr<void> keep;
};

// How a buffer drawn on the GPU lies in its memory, as Window.attach gives it.
struct GpuLayout {
  // One of the layout's memory planes after the pixels.
  struct Plane {
    uint32_t offset = 0;
    uint32_t pitch = 0;
  };

  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0;
  uint32_t offset = 0;
  // A DRM format modifier: zero for linear.
  uint64_t modifier = 0;
  // Whether the pixels are premultiplied 0xAARRGGBB, which the Scene blends over what is beneath,
  // rather than opaque ones whose top byte is unused.
  bool premultiplied = false;
  // Whether they are opaque with ten bits a component, red in the highest after two unused ones,
  // rather than eight. Never premultiplied as well.
  bool tenBits = false;
  // The modifier's memory planes after the pixels: its compression metadata, if it has any. For
  // video samples, the chroma plane.
  std::vector<Plane> planes;
  // For video samples rather than pixels, how they become colors; `stride` and `offset` are then
  // the luma plane's, and `modifier` says how each plane is tiled.
  std::optional<Samples> samples;
};

// A buffer the client drew on the GPU: descriptors standing for its GpuResource and, for video
// samples given apart, the chroma plane's, kept open while the buffer lasts, and its layout, so any
// device can import it as Window.attach did. Keeping them holds nothing the import did not: the
// compositor's own import keeps the client's memory alive for as long.
struct GpuSource {
  GpuSource() = default;
  ~GpuSource() {
    for (auto descriptor : {resource, chroma}) {
      if (descriptor >= 0) {
        ::close(descriptor);
      }
    }
  }
  GpuSource(const GpuSource &) = delete;
  GpuSource &operator=(const GpuSource &) = delete;

  int resource = -1;
  int chroma = -1;
  GpuLayout layout;
};

// Makes window buffers and says which image the Scene draws each with. The Screen's is the
// backend's; see services/windows.md.
class Buffers {
public:
  virtual ~Buffers() = default;

  // Memory for a `width` by `height` buffer, translucent or opaque, or nothing with `why`.
  virtual std::optional<WindowMemory> make(uint32_t width, uint32_t height, bool translucent,
                                           std::string &why) = 0;

  // Memory for a `width` by `height` buffer of video samples, or nothing with `why`.
  virtual std::optional<WindowMemory> makeSamples(uint32_t width, uint32_t height,
                                                  const Samples &samples, std::string &why) = 0;

  // The image `scene` draws a buffer with, for the canvas it composes into now, as the buffer is
  // shown: called each time it is, which is how a mirror learns its buffer has changed. Each output
  // has a scene of its own and may compose on a CPU or a GPU, so the image follows the scene.
  virtual Drawn drawn(const WindowMemory &memory, const Scene &scene) = 0;

  // A buffer of memory the client drew on the GPU, given by a channel to its GpuResource, and for
  // video samples, by one to the chroma plane's where that is given apart, or nothing with `why`
  // and the error Window.attach answers.
  virtual std::optional<WindowMemory> attach(desktop::base::Channel resource,
                                             desktop::base::Channel chroma, const GpuLayout &layout,
                                             std::string &why, desktop::SystemCallError &error) {
    why = "the compositor composes on the CPU";
    error = desktop::SystemCallError::kNoCall;
    return std::nullopt;
  }
};

// Buffers in ordinary pages, which the compositor maps and draws on the CPU.
class RasterBuffers : public Buffers {
public:
  std::optional<WindowMemory> make(uint32_t width, uint32_t height, bool translucent,
                                   std::string &why) override {
    auto stride = width * static_cast<uint32_t>(sizeof(uint32_t));
    auto size = static_cast<size_t>(stride) * height;

    try {
      WindowMemory memory;
      memory.pages = desktop::base::PagesetRef::create(size);
      memory.pages.alloc(0, size);
      auto mapping = std::make_shared<desktop::base::Vmar>(
          desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, size));
      auto *pixels = reinterpret_cast<uint32_t *>(
          mapping->map(memory.pages, size, desktop::MemoryPermissions::kReadWrite,
                       desktop::MemoryCache::kWriteBack, 0, mapping->start()));
      memory.raster = desktop::drawing::borrowRaster({pixels, width, height, stride, translucent});
      if (!memory.raster) {
        why = "no image of its pixels";
        return std::nullopt;
      }
      memory.keep = std::move(mapping);
      memory.stride = stride;
      memory.charged = true;
      memory.translucent = translucent;
      return memory;
    } catch (const std::exception &thrown) {
      why = thrown.what();
      return std::nullopt;
    }
  }

  // Two pagesets, one a plane, which the compositor maps.
  std::optional<WindowMemory> makeSamples(uint32_t width, uint32_t height, const Samples &samples,
                                          std::string &why) override {
    auto lumaStride = lumaRowBytes(samples, width);
    auto chromaStride = chromaRowBytes(samples, width);
    auto lumaSize = static_cast<size_t>(lumaStride) * height;
    auto chromaSize = static_cast<size_t>(chromaStride) * chromaRows(height);
    try {
      WindowMemory memory;
      memory.pages = desktop::base::PagesetRef::create(lumaSize);
      memory.pages.alloc(0, lumaSize);
      memory.chroma = desktop::base::PagesetRef::create(chromaSize);
      memory.chroma.alloc(0, chromaSize);
      struct Mapped {
        desktop::base::Vmar luma;
        desktop::base::Vmar chroma;
      };
      auto mapped = std::make_shared<Mapped>();
      mapped->luma = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, lumaSize);
      mapped->chroma = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, chromaSize);
      memory.lumaAt = reinterpret_cast<const uint8_t *>(
          mapped->luma.map(memory.pages, lumaSize, desktop::MemoryPermissions::kRead,
                           desktop::MemoryCache::kWriteBack, 0, mapped->luma.start()));
      memory.chromaAt = reinterpret_cast<const uint8_t *>(
          mapped->chroma.map(memory.chroma, chromaSize, desktop::MemoryPermissions::kRead,
                             desktop::MemoryCache::kWriteBack, 0, mapped->chroma.start()));
      memory.keep = std::move(mapped);
      memory.stride = lumaStride;
      memory.chromaStride = chromaStride;
      memory.charged = true;
      memory.samples = samples;
      memory.width = width;
      memory.height = height;
      return memory;
    } catch (const std::exception &thrown) {
      why = thrown.what();
      return std::nullopt;
    }
  }

  Drawn drawn(const WindowMemory &memory, const Scene &) override {
    return {pixelsOf(memory), memory.keep};
  }
};
} // namespace desktop::compositor
