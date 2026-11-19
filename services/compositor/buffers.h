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
#include <vector>

namespace desktop::compositor {

// A window buffer the display can show as it is, in place of a composed screen; the GPU backend
// makes and presents these. See services/windows.md, Showing a buffer as it is.
struct Scanout;

// A copy of a buffer that the GPU composing now cannot sample; see Mirror below.
struct Mirror;

// What one output draws; see scene.h.
class Scene;

// The memory behind one window buffer: the pages its client maps and draws into, and the images
// the Scene draws it with. See Window.acquire in window.capnp. A buffer the client drew on the GPU
// (Window.attach) has neither pages nor a raster image, only a texture.
struct WindowMemory {
  // Duplicated to the client, which maps them writable. At least `stride` times the height.
  desktop::base::Pageset pages;
  uint32_t stride = 0;

  // Whether the compositor made the pages itself and so pays for them, which lets it pass the
  // charge to the client the buffer is for. Pages exported by a GPU driver are that driver's to
  // charge.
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

  // The image last drawn from it in a window's color space (WindowService::sceneBuffer), the image
  // it was made from and the space, kept so a raster image is not uploaded again at every commit.
  mutable sk_sp<SkImage> described;
  mutable uint32_t describedFrom = 0;
  mutable sk_sp<SkColorSpace> describedSpace;
};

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
  // The modifier's memory planes after the pixels: its compression metadata, if it has any.
  std::vector<Plane> planes;
};

// Makes window buffers and says which image the Scene draws each with. The Screen's is the
// backend's; see services/windows.md.
class Buffers {
public:
  virtual ~Buffers() = default;

  // Memory for a `width` by `height` buffer, translucent or opaque, or nothing with `why`.
  virtual std::optional<WindowMemory> make(uint32_t width, uint32_t height, bool translucent,
                                           std::string &why) = 0;

  // The image `scene` draws a buffer with, for the canvas it composes into now, as the buffer is
  // shown: called each time it is, which is how a mirror learns its buffer has changed. Each output
  // has a scene of its own and may compose on a CPU or a GPU, so the image follows the scene.
  virtual Drawn drawn(const WindowMemory &memory, const Scene &scene) = 0;

  // A buffer of memory the client drew on the GPU, given by a channel to its GpuResource, or
  // nothing with `why` and the error Window.attach answers.
  virtual std::optional<WindowMemory> attach(desktop::base::Channel resource,
                                             const GpuLayout &layout, std::string &why,
                                             desktop::SystemCallError &error) {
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

  Drawn drawn(const WindowMemory &memory, const Scene &) override {
    return {memory.raster, memory.keep};
  }
};
} // namespace desktop::compositor
