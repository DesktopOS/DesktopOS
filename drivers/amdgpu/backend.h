/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU service backend
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "../gpuservice/backend.h"
#include "../gpuservice/server.h"
#include "native.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace desktop::amdgpu {

using gpuservice::Client;

// The native GPU service's backend for the AMD driver (drivers/gpuservice): a NativeContext for
// each GpuContext, speaking Mesa's amdgpu native-context protocol, the capset libdrm would describe
// the device with, and presenting through the display engine's pipes. See drivers/gpu.md.
class AmdBackend final : public gpuservice::Backend {
public:
  explicit AmdBackend(Device &device) : device_(device) {}

  // How many contexts one client that is not the display's may hold, and how many VMIDs are kept
  // for the display's clients: the compositor holds one, and two while the context a reset lost
  // still has buffers on the screen.
  static constexpr size_t kContextsPerClient = 4;
  static constexpr uint32_t kVmidsKeptForDisplay = 2;

  ::GpuProtocol protocol() const override { return ::GpuProtocol::AMDGPU_NATIVE; }
  // virglrenderer's DRM capset has only version 0.
  uint32_t capsetVersion() const override { return 0; }
  std::vector<uint8_t> capset() const override { return device_.info.capset(); }
  // The frame buffer memory a context of the caller's may take: all of it for the display's
  // clients, and what is left of it once the display's share is kept for anyone else's.
  uint64_t apertureSize(bool display) const override;
  uint32_t maxTimelines() const override { return kTimelines; }
  // The layouts TiledFormat names, the compressed one first unless displaydcc=0.
  std::vector<uint64_t> presentModifiers() const override;

  size_t contextsPerClient() const override { return kContextsPerClient; }
  // Only kVmidsKeptForDisplay VMIDs are left.
  const char *reserved() const override;
  std::unique_ptr<gpuservice::BackendContext> createContext(const Client &client,
                                                            const char *&reason) override;

  uint32_t presentTimeline() const override { return kPresentTimeline; }
  // Flips an output's pipe to this buffer; see The display engine in the README. It must be frame
  // buffer memory holding the output's mode: its size and 32-bit pixels, either linear with the
  // pipe's pitch from an offset the display engine can start at, or in one of the layouts
  // TiledFormat names, whole 64 KB blocks from a block boundary. A compressed one's metadata is in
  // the same memory, from a block boundary, with the pitch a surface of the mode's width has.
  base::Async<gpuservice::Presented> present(gpuservice::BackendContext &context,
                                             gpuservice::BackendObject &object,
                                             const gpuservice::Presentation &presentation,
                                             std::function<void()> shown) override;

  // A GPUVM fault the IH reported in `vmid` on `hub` (kGfxhubNumber or kMmhubNumber): its context,
  // if one of `server`'s clients', is lost.
  void fault(gpuservice::Server &server, uint32_t vmid, uint64_t address, uint32_t status,
             uint32_t hub);

  // A ring rejected a packet (a bad opcode or a privileged register or instruction): every context
  // of `server`'s with work on it is lost.
  void ringFailed(gpuservice::Server &server, uint32_t timeline);

  // The client whose context has `vm` as its address space, if one of `server`'s clients'.
  std::optional<Client> clientOf(gpuservice::Server &server, const Context &vm);

private:
  Device &device_;
};
} // namespace desktop::amdgpu
