/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Native GPU service
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "backend.h"
#include "client.h"

#include <base/executor.h>
#include <chrono>
#include <cstddef>
#include <functional>
#include <gpu.rpc.h>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace desktop::gpuservice {

class ContextService;
class ResourceService;

// The Gpu interface over a backend's native-context protocol: the capset the backend describes the
// device with, and a BackendContext for each GpuContext. See drivers/gpu.md. Every caller's
// connection reaches the one server, telling it whether resources made or adopted through it may
// be presented: those through the display's accelerator may, those through the gpu device may not.
//
// Completion tokens hold the context, the timeline and the sequence on it, so a dependency names
// the timeline it waits on; the low 32 bits are the sequence, as <gpu/progress.h> requires.
class Server {
public:
  using CapabilitiesContext = rpc::Gpu::Service::CapabilitiesContext;
  using CreateContextContext = rpc::Gpu::Service::CreateContextContext;
  using AdoptContext = rpc::Gpu::Service::AdoptContext;
  using PowerReportContext = rpc::Gpu::Service::PowerReportContext;
  using PowerSampleContext = rpc::Gpu::Service::PowerSampleContext;

  // Serves `backend`'s contexts on `device`, which `name` names to callers.
  Server(Device &device, Backend &backend, std::string name);
  ~Server();

  // The aperture is the memory a context of the caller's may take (Backend::apertureSize), where
  // the caller is one of the display's clients if `display`.
  base::rpc::Handled capabilities(CapabilitiesContext context, bool display);
  // Refused if the client's program is barred (kAccessDenied), or, for a client not the display's,
  // if it holds kContextsPerClient already, or kContextsPerGuest for a virtual machine's
  // (kNotReady, as when the backend has no room for another). The context's system memory is
  // charged to the client's payer.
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

  // How many contexts one client that is not the display's may hold, and how many a virtual
  // machine may, whose programs each have their own.
  static constexpr size_t kContextsPerClient = 16;
  static constexpr size_t kContextsPerGuest = 64;

  // How many times within kHangWindow one program's work may hang the GPU before it is barred, so a
  // client that hangs it again at once cannot keep it busy recovering; and how many times all of a
  // virtual machine's may, whose programs name themselves.
  static constexpr size_t kHangsPerProgram = 3;
  static constexpr size_t kHangsPerGuest = 5;
  static constexpr auto kHangWindow = std::chrono::seconds(60);

  // How many contexts clients hold.
  size_t contextCount() const { return contexts_.size(); }

  // Calls `visit` with each context a client holds that has not closed, and that client, as a
  // backend finds the contexts a fault or a failed ring loses.
  void visit(const std::function<void(BackendContext &, const Client &)> &visit);

  // Counts a hang of the GPU against `client`, whose work it was. Past kHangsPerProgram its program
  // is barred, and past kHangsPerGuest a virtual machine is: the contexts are lost, and new ones
  // refused until the driver starts again, or for a virtual machine until it is started again.
  void blame(const Client &client);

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

  // Whom a hang is counted against and a bar applies to, as a name no two share: an application,
  // whichever of its sessions it is, or a program of one virtual machine, or with `whole` all of
  // the virtual machine.
  static std::string culprit(const Client &client, bool whole);
  bool barred(const Client &client) const {
    return barred_.contains(culprit(client, false)) || barred_.contains(culprit(client, true));
  }

  struct Hang {
    std::chrono::steady_clock::time_point at;
    std::string program;
    std::string guest;
  };

  struct Entry {
    std::unique_ptr<ContextService> service;
    std::unique_ptr<rpc::GpuContext::Server> server;
  };

  Device &device_;
  Backend &backend_;
  std::string name_;
  std::vector<uint8_t> capset_;
  std::vector<Entry> contexts_;
  std::function<std::string()> powerReport_;
  std::function<void(::Gpu::PowerSampleResults::Builder)> powerSample_;
  uint32_t nextId_ = 1;
  std::vector<Hang> hangs_;
  std::set<std::string> barred_;
};
} // namespace desktop::gpuservice
