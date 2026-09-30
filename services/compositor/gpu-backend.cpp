/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Composing on the GPU
 *   Desktop Core Program
 **********************************************************/
#include "gpu-backend.h"
#include <base/log.h>
#include <drawing/raster.h>
#include <drawing/vulkan.h>
#include <gpu/native.h>
#include <unistd.h>

namespace desktop::compositor {
namespace {
// What keeps a GPU window buffer valid: the shared image, the compositor's import of its memory,
// and the compositor's own mapping of the pages, for the raster image. Destroyed in reverse: the
// mapping, then the import, then the image, whose memory Graphite frees once nothing submitted
// samples it.
struct Shared {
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

std::unique_ptr<GpuBackend> GpuBackend::open(uint32_t width, uint32_t height, std::string &why) {
  auto backend = std::unique_ptr<GpuBackend>(new GpuBackend());

  // Checked first, since it costs one call where making a Vulkan context loads Mesa: only a GPU the
  // AMD driver serves can share window memory and present.
  backend->gpu_ = desktop_gpu_open(DESKTOP_GPU_PROTOCOL_AMDGPU_NATIVE);
  if (!backend->gpu_) {
    why = "no GPU speaks the AMD native protocol";
    return nullptr;
  }

  backend->context_ = drawing::VulkanContext::create(why, drawing::VulkanContext::Use::kDisplay);
  if (!backend->context_) {
    return nullptr;
  }
  backend->display_ = drawing::VulkanDisplay::open(*backend->context_, why);
  if (!backend->display_) {
    return nullptr;
  }

  auto size = backend->display_->size();
  if (static_cast<uint32_t>(size.width()) != width ||
      static_cast<uint32_t>(size.height()) != height) {
    why = "the Vulkan display is " + std::to_string(size.width()) + "x" +
          std::to_string(size.height()) + ", not the screen's " + std::to_string(width) + "x" +
          std::to_string(height);
    return nullptr;
  }
  backend->width_ = width;
  backend->height_ = height;
  return backend;
}

GpuBackend::~GpuBackend() {
  display_.reset();
  context_.reset();
  if (gpu_) {
    desktop_gpu_close(gpu_);
  }
}

const std::string &GpuBackend::deviceName() const { return context_->deviceName(); }

std::optional<WindowMemory> GpuBackend::make(uint32_t width, uint32_t height, std::string &why) {
  if (!display_) {
    why = "the GPU backend is closed";
    return std::nullopt;
  }

  auto shared = std::make_shared<Shared>();
  shared->image = context_->makeSharedImage(
      display_->recorder(), {static_cast<int>(width), static_cast<int>(height)}, why);
  if (!shared->image) {
    return std::nullopt;
  }

  // Opened again through the compositor's own connection to the driver, which gives the pages.
  auto descriptor = shared->image->exportMemory();
  if (descriptor < 0) {
    why = "its memory could not be exported";
    return std::nullopt;
  }
  shared->import = desktop_gpu_resource_import(gpu_, descriptor);
  ::close(descriptor);
  uint64_t handle = 0;
  uint64_t size = 0;
  uint32_t cache = 0;
  if (!shared->import || desktop_gpu_resource_pages(shared->import, &handle, &size, &cache)) {
    why = shared->import ? "its pages could not be had" : "its memory could not be imported";
    return std::nullopt;
  }

  WindowMemory memory;
  auto stride = shared->image->rowBytes();
  try {
    memory.pages = desktop::base::Pageset(
        desktop::base::PagesetRef(desktop::PagesetHandle(handle), static_cast<size_t>(size)));
    shared->mapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, size);
    auto *pixels = reinterpret_cast<uint32_t *>(
        shared->mapping.map(memory.pages, size, desktop::MemoryPermissions::kReadWrite,
                            static_cast<desktop::MemoryCache>(cache), 0, shared->mapping.start()));
    memory.raster = drawing::borrowRaster({pixels, width, height, stride});
  } catch (const std::exception &thrown) {
    why = thrown.what();
    return std::nullopt;
  }
  if (!memory.raster) {
    why = "no image of its pixels";
    return std::nullopt;
  }

  memory.size = static_cast<size_t>(size);
  memory.stride = stride;
  memory.texture = shared->image->image();
  memory.keep = std::move(shared);
  return memory;
}

SkCanvas *GpuBackend::begin(Scene &scene) {
  current_ = display_ ? display_->acquire() : nullptr;
  if (!current_) {
    return nullptr;
  }

  // What this image holds is the screen as of its last pass, so it is brought up to date first.
  const auto &output = scene.output();
  if (auto found = missed_.find(current_); found == missed_.end()) {
    scene.damage(Rectangle{0, 0, output.width, output.height});
  } else {
    for (const auto &rectangle : found->second) {
      scene.damage(rectangle);
    }
    found->second.clear();
  }
  return current_->getCanvas();
}

bool GpuBackend::finish(const std::vector<Rectangle> &drawn) {
  for (auto &[surface, missed] : missed_) {
    if (surface == current_) {
      continue;
    }

    missed.insert(missed.end(), drawn.begin(), drawn.end());

    // As the Scene bounds its own damage: past this many, one rectangle holding them all.
    if (missed.size() > Scene::kMaximumDamage) {
      auto all = missed.front();
      for (const auto &rectangle : missed) {
        all = all.join(rectangle);
      }
      missed.assign(1, all);
    }
  }
  missed_.try_emplace(current_);
  current_ = nullptr;
  return display_->present();
}

void GpuBackend::close() {
  display_.reset();
  missed_.clear();
  current_ = nullptr;
}
} // namespace desktop::compositor
