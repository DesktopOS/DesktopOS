/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU service backend
 *   Desktop Drivers
 **********************************************************/
#include "backend.h"

#include "display.h"

#include <base/commandline.h>
#include <base/log.h>
#include <drm-uapi/drm_fourcc.h>

namespace desktop::amdgpu {
namespace {

// Presentation formats, as virtio-gpu numbers them (<gpu/native.h>). Both have the byte order of
// the display engine's 32-bit ARGB, the format firmware's surface uses, which the pipe keeps.
constexpr uint32_t kFormatB8G8R8A8 = 1;
constexpr uint32_t kFormatB8G8R8X8 = 2;
// And <gpu/native.h>'s 10-bit format, which virtio-gpu has no number for, the pipe's ARGB2101010.
constexpr uint32_t kFormatA2R10G10B10 = 0x100;

// Where a presented surface may start within its buffer. The display engine's own requirement is
// not established; 256 bytes is a conservative choice, and the buffers in the laptop's Linux trace
// were aligned far more.
constexpr uint64_t kSurfaceAlignment = 256;

// displaydcc=0 on the boot line: the display neither offers nor accepts the compressed layout, so
// every surface it scans out is tiled or linear. See README.md#compressed-surfaces.
bool compressedScanout() {
  static const bool allowed = base::commandLineOption("displaydcc") != "0";
  return allowed;
}
} // namespace

uint64_t AmdBackend::apertureSize(bool display) const {
  auto reserve = display ? 0 : device_.limits.vramReserve;
  auto heap = device_.heap.size();
  return (heap > reserve) ? heap - reserve : 0;
}

std::vector<uint64_t> AmdBackend::presentModifiers() const {
  if (!device_.display) {
    return {};
  }
  // The compressed layout first, as Linux offers it: DCC is meant to save memory traffic in drawing
  // and in scanning out, which has not been measured here.
  const auto &facts = device_.info.facts();
  TiledFormat tiled(facts.gbAddrConfig, facts.externalRevision);
  if (compressedScanout()) {
    return {tiled.compressedModifier, tiled.modifier};
  }
  return {tiled.modifier};
}

const char *AmdBackend::reserved() const {
  return (device_.vmids.available() <= kVmidsKeptForDisplay)
             ? "the VMIDs left are kept for the display's clients"
             : nullptr;
}

std::unique_ptr<gpuservice::BackendContext> AmdBackend::createContext(const Client &client,
                                                                      const char *&reason) {
  auto native = NativeContext::create(device_, client.display, client.payer, reason);
  if (native) {
    native->vm().setOwner(client.application);
  }
  return native;
}

base::Async<gpuservice::Presented> AmdBackend::present(gpuservice::BackendContext &context,
                                                       gpuservice::BackendObject &object,
                                                       const gpuservice::Presentation &request,
                                                       std::function<void()> shown) {
  // Every context and buffer of the service is one of this driver's.
  auto &native = static_cast<NativeContext &>(context);
  const auto &buffer = *static_cast<NativeContext::Object &>(object).buffer;
  auto *presenter = device_.display ? device_.display->presenterFor(request.output) : nullptr;
  auto format = request.format;
  auto offset = uint64_t{request.offset};
  if (buffer.heap() != Buffer::Heap::kVram) {
    co_return {SystemCallError::kInvalid};
  }
  if (!presenter) {
    auto *display = device_.display;
    co_return {(display && display->has(request.output)) ? SystemCallError::kNotReady
                                                         : SystemCallError::kInvalid};
  }
  const auto &mode = presenter->mode();
  auto stride = request.stride;
  auto modifier = request.modifier;
  auto metaOffset = uint64_t{request.metaOffset};
  auto metaPitch = request.metaPitch;
  const auto &facts = device_.info.facts();
  TiledFormat tiled(facts.gbAddrConfig, facts.externalRevision);
  auto compressed = compressedScanout() && (modifier == tiled.compressedModifier);
  auto gpu = buffer.gpu();
  auto size = buffer.size();
  auto layout = presenter->linear();
  auto alignment = kSurfaceAlignment;
  auto bytes = uint64_t{mode.bytes()};
  auto sized = stride == mode.pitch * 4;
  if ((modifier == tiled.modifier) || compressed) {
    auto pitch = stride / 4;
    auto rows = (uint64_t{mode.height} + TiledFormat::kBlockPixels - 1) /
                TiledFormat::kBlockPixels * TiledFormat::kBlockPixels;
    layout = compressed ? presenter->compressed(tiled, pitch, metaPitch)
                        : presenter->tiled(tiled, pitch);
    alignment = TiledFormat::kBlockBytes;
    bytes = uint64_t{stride} * rows;
    sized = !(stride % 4) && (pitch >= mode.width) && (pitch <= kSurfacePitchMask + 1) &&
            !(pitch % TiledFormat::kBlockPixels);
  } else if (modifier != DRM_FORMAT_MOD_LINEAR) {
    sized = false;
  }
  // The metadata the display reads, which only a compressed layout has: in this memory, from a
  // block boundary, its pitch the one the deadlines were worked out for, and all of it inside.
  if (compressed) {
    sized = sized && (metaPitch == TiledFormat::metaPitch(mode.width)) &&
            !((gpu + metaOffset) % TiledFormat::kBlockBytes) && (metaOffset <= size) &&
            (TiledFormat::metaBytes(metaPitch, mode.height) <= size - metaOffset);
  } else if (metaOffset || metaPitch) {
    sized = false;
  }
  if (!sized || (request.width != mode.width) || (request.height != mode.height) ||
      ((format != kFormatB8G8R8A8) && (format != kFormatB8G8R8X8) &&
       (format != kFormatA2R10G10B10)) ||
      ((gpu + offset) % alignment) || (offset > size) || (bytes > size - offset)) {
    co_return {SystemCallError::kInvalid};
  }
  if (presenter->blanked()) {
    co_return {SystemCallError::kNotReady};
  }

  auto &vm = native.vm();
  auto sequence = vm.nextSequence(kPresentTimeline);
  layout.format = format == kFormatA2R10G10B10 ? kSurfaceFormatArgb2101010 : kSurfaceFormatArgb8888;
  Presenter::Surface surface{gpu + offset, compressed ? gpu + metaOffset : 0, layout};
  auto flipped = co_await presenter->show(surface, &vm, [&vm, sequence, shown = std::move(shown)] {
    vm.complete(kPresentTimeline, sequence);
    shown();
  });
  // The output was put out meanwhile.
  if (!flipped) {
    co_return {SystemCallError::kNotReady};
  }
  co_return {SystemCallError::kSuccess, sequence};
}

void AmdBackend::fault(gpuservice::Server &server, uint32_t vmid, uint64_t address, uint32_t status,
                       uint32_t hub) {
  server.visit([&](gpuservice::BackendContext &context, const Client &) {
    auto &native = static_cast<NativeContext &>(context);
    if (native.vm().vmid() == vmid) {
      base::logError("GPU context in VMID %u faulted at GPU %llx on the %s (status %08x); it is "
                     "lost.",
                     vmid, static_cast<unsigned long long>(address),
                     (hub == kMmhubNumber) ? "MMHUB" : "GFXHUB", status);
      native.fault(address, status, hub);
    }
  });
}

void AmdBackend::ringFailed(gpuservice::Server &server, uint32_t timeline) {
  auto *ring = (timeline < kTimelines) ? device_.rings[timeline] : nullptr;
  if (!ring) {
    return;
  }
  server.visit([ring](gpuservice::BackendContext &context, const Client &) {
    auto &native = static_cast<NativeContext &>(context);
    if (ring->pending(native.vm())) {
      native.lose();
    }
  });
}

std::optional<Client> AmdBackend::clientOf(gpuservice::Server &server, const Context &vm) {
  std::optional<Client> found;
  server.visit([&](gpuservice::BackendContext &context, const Client &client) {
    if (!found && (&static_cast<NativeContext &>(context).vm() == &vm)) {
      found = client;
    }
  });
  return found;
}
} // namespace desktop::amdgpu
