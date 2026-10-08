/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AMD GPU service
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "native.h"

#include <base/executor.h>
#include <gpu.rpc.h>
#include <memory>
#include <string>
#include <vector>

namespace desktop::amdgpu {

class ContextService;

// The Gpu interface over the amdgpu native-context protocol: the capset libdrm would describe the
// device with, and a NativeContext for each GpuContext. See drivers/gpu.md.
//
// Completion tokens hold the context, the timeline and the sequence on it, so a dependency names
// the timeline it waits on; the low 32 bits are the sequence, as <gpu/progress.h> requires.
class NativeServer : public rpc::Gpu::Service {
public:
  NativeServer(Device &device, std::string name);
  ~NativeServer();

  base::rpc::Handled capabilities(CapabilitiesContext context) override;
  base::rpc::Handled createContext(CreateContextContext context) override;

  // A GPUVM fault the IH reported in `vmid`: its context, if a client's, is lost.
  void fault(uint32_t vmid, uint64_t address, uint32_t status);

  // A ring rejected a packet (a bad opcode or a privileged register or instruction): every context
  // with work on it is lost.
  void ringFailed(uint32_t timeline);

  // A ring retired submissions: waiters on it recheck.
  void retired() { device_.retired.notify(); }

  // While suspended, whatever would reach the device waits; then it goes on, and waiters for ring
  // space recheck.
  void hold() { device_.held = true; }
  void release() {
    device_.held = false;
    device_.awake.notify();
    device_.retired.notify();
  }

private:
  friend class ContextService;

  struct Entry {
    std::unique_ptr<ContextService> service;
    std::unique_ptr<rpc::GpuContext::Server> server;
  };

  Device &device_;
  std::string name_;
  std::vector<uint8_t> capset_;
  std::vector<Entry> contexts_;
  uint32_t nextId_ = 1;
};
} // namespace desktop::amdgpu
