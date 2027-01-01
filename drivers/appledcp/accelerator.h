/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a Mac's GPU drew, on its displays
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/channel.h>
#include <base/device.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/rpc/server.h>
#include <cstddef>
#include <cstdint>
#include <gpu.rpc.h>
#include <memory>
#include <optional>
#include <vector>

namespace desktop::apple_dcp {
class Displays;

// Memory a GPU drew in, and where the displays that have shown it reach it. They let it go when
// this ends.
class GpuBuffer {
public:
  explicit GpuBuffer(base::Pageset pages);
  ~GpuBuffer();
  GpuBuffer(const GpuBuffer &) = delete;
  GpuBuffer &operator=(const GpuBuffer &) = delete;

  size_t size() const { return size_; }

  // Where `device` reaches it, if it can. The device is the same one each time, and outlasts this.
  std::optional<uint64_t> reach(const base::Device &device);

private:
  struct Mapping {
    const base::Device *device = nullptr;
    uint64_t address = 0;
  };

  base::Pageset pages_;
  size_t size_;
  std::vector<Mapping> mappings_;
};

// The GPU of the displays as far as they have one: what shows buffers of the GPU's own driver,
// which is another program, and does nothing else. See drivers/gpu.md#the-apple-native-context.
class Accelerator final : public rpc::Gpu::Service {
public:
  Accelerator(base::Executor &executor, Displays &displays);
  ~Accelerator();

  // Serves it on `channel`.
  void serve(base::Channel channel);

  base::rpc::Handled capabilities(CapabilitiesContext context) override;
  base::rpc::Handled createContext(CreateContextContext context) override;
  base::rpc::Handled adopt(AdoptContext context) override;
  base::rpc::Handled powerReport(PowerReportContext context) override;
  base::rpc::Handled powerSample(PowerSampleContext context) override;

private:
  class Adopted;

  base::Async<base::Pageset> memoryOf(base::Channel channel);

  base::Executor &executor_;
  Displays &displays_;
  std::vector<std::unique_ptr<rpc::Gpu::Server>> callers_;
  std::vector<std::unique_ptr<Adopted>> adopted_;
};
} // namespace desktop::apple_dcp
