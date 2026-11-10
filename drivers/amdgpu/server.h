/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU service
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "native.h"

#include <base/executor.h>
#include <functional>
#include <gpu.rpc.h>
#include <memory>
#include <string>
#include <vector>

namespace desktop::amdgpu {

class ContextService;
class ResourceService;

// The Gpu interface over the amdgpu native-context protocol: the capset libdrm would describe the
// device with, and a NativeContext for each GpuContext. See drivers/gpu.md. Every caller's
// connection reaches the one server, telling it whether resources made or adopted through it may
// be presented: those through the display's accelerator may, those through the gpu device may not.
//
// Completion tokens hold the context, the timeline and the sequence on it, so a dependency names
// the timeline it waits on; the low 32 bits are the sequence, as <gpu/progress.h> requires.
class NativeServer {
public:
  using CapabilitiesContext = rpc::Gpu::Service::CapabilitiesContext;
  using CreateContextContext = rpc::Gpu::Service::CreateContextContext;
  using AdoptContext = rpc::Gpu::Service::AdoptContext;
  using PowerReportContext = rpc::Gpu::Service::PowerReportContext;

  NativeServer(Device &device, std::string name);
  ~NativeServer();

  base::rpc::Handled capabilities(CapabilitiesContext context);
  base::rpc::Handled createContext(CreateContextContext context, bool presents);
  base::rpc::Handled adopt(AdoptContext context, bool presents);
  base::rpc::Handled powerReport(PowerReportContext context);

  // Gives the text of Gpu.powerReport, which the driver that owns the engines composes.
  void onPowerReport(std::function<std::string()> report) { powerReport_ = std::move(report); }

  // How many contexts clients hold.
  size_t contextCount() const { return contexts_.size(); }

  // A GPUVM fault the IH reported in `vmid` on `hub` (kGfxhubNumber or kMmhubNumber): its context,
  // if a client's, is lost.
  void fault(uint32_t vmid, uint64_t address, uint32_t status, uint32_t hub);

  // A ring rejected a packet (a bad opcode or a privileged register or instruction): every context
  // with work on it is lost.
  void ringFailed(uint32_t timeline);

  // The GPU cannot be brought back: every context is lost and no more are made (kNoCall), so
  // clients move on, as to the CPU.
  void fail();

  // A ring retired submissions: waiters on it recheck.
  void retired() { device_.retired.notify(); }

  // While suspended or being reset, whatever would reach the device waits; then it goes on, and
  // waiters for ring space recheck.
  void hold() { device_.held = true; }
  void release() {
    device_.held = false;
    device_.awake.notify();
    device_.retired.notify();
  }

private:
  friend class ContextService;

  // The resource served on the channel whose object ID is `channel`, through any connection, or
  // null.
  ResourceService *serving(uint64_t channel);

  struct Entry {
    std::unique_ptr<ContextService> service;
    std::unique_ptr<rpc::GpuContext::Server> server;
  };

  Device &device_;
  std::string name_;
  std::vector<uint8_t> capset_;
  std::vector<Entry> contexts_;
  std::function<std::string()> powerReport_;
  uint32_t nextId_ = 1;
};
} // namespace desktop::amdgpu
