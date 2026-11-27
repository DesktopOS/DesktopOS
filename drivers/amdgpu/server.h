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
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace desktop::amdgpu {

class ContextService;
class ResourceService;

// Who opened the connection a context was made through, as the Device Manager names the caller:
// its session in the Loader and its program's name, empty for one the driver cannot name, such as
// the display's accelerator.
struct Client {
  uint64_t session = 0;
  std::string application;
  // Whether the caller may open the display, as only system programs such as the compositor may.
  // Such a client is not limited in contexts and may take the VMIDs kept back from the others.
  bool display = false;
  // The process its contexts' system memory is charged to: the program that opened the gpu
  // device, or the display whose accelerator this is, as the Device Manager passed it on. Null for
  // the manager's own opens, whose memory stays the driver's.
  Payer payer;
};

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
  using PowerSampleContext = rpc::Gpu::Service::PowerSampleContext;

  NativeServer(Device &device, std::string name);
  ~NativeServer();

  // How many contexts one client that is not the display's may hold, and how many VMIDs are kept
  // for the display's clients: the compositor holds one, and two while the context a reset lost
  // still has buffers on the screen.
  static constexpr size_t kContextsPerClient = 4;
  static constexpr uint32_t kVmidsKeptForDisplay = 2;

  // The aperture is the frame buffer memory a context of the caller's may take: all of it for the
  // display's clients (`display`), and what is left of it once the display's share is kept for
  // anyone else's.
  base::rpc::Handled capabilities(CapabilitiesContext context, bool display);
  // Refused if the client's program is barred (kAccessDenied), or, for a client not the display's,
  // if it holds kContextsPerClient already or only the VMIDs kept for the display are left
  // (kNotReady, as when none is left). The context's system memory is charged to the client's
  // payer.
  base::rpc::Handled createContext(CreateContextContext context, bool presents, Client client);
  base::rpc::Handled adopt(AdoptContext context, bool presents);
  base::rpc::Handled powerReport(PowerReportContext context);
  base::rpc::Handled powerSample(PowerSampleContext context);

  // Gives the text of Gpu.powerReport, which the driver that owns the engines composes.
  void onPowerReport(std::function<std::string()> report) { powerReport_ = std::move(report); }
  // Fills Gpu.powerSample's answer, which the driver that owns the engines does.
  void onPowerSample(std::function<void(::Gpu::PowerSampleResults::Builder)> sample) {
    powerSample_ = std::move(sample);
  }

  // How many contexts clients hold.
  size_t contextCount() const { return contexts_.size(); }

  // A GPUVM fault the IH reported in `vmid` on `hub` (kGfxhubNumber or kMmhubNumber): its context,
  // if a client's, is lost.
  void fault(uint32_t vmid, uint64_t address, uint32_t status, uint32_t hub);

  // A ring rejected a packet (a bad opcode or a privileged register or instruction): every context
  // with work on it is lost.
  void ringFailed(uint32_t timeline);

  // The client whose context has `vm` as its address space, if a client's.
  std::optional<Client> clientOf(const Context &vm) const;

  // Stops serving `application`: its contexts are lost, and it is refused new ones until the driver
  // starts again.
  void bar(const std::string &application, const char *why);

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
  std::function<void(::Gpu::PowerSampleResults::Builder)> powerSample_;
  uint32_t nextId_ = 1;
  std::set<std::string> barred_;
};
} // namespace desktop::amdgpu
