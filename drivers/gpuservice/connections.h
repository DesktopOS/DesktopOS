/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   GPU service connections
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "client.h"
#include "server.h"

#include <base/async.h>
#include <base/executor.h>
#include <base/rpc/server.h>
#include <base/waiters.h>
#include <device.rpc.h>
#include <gpu.rpc.h>
#include <memory>
#include <vector>

namespace desktop::gpuservice {

// Whether callers get a GPU. Callers that arrive while the driver is still bringing the GPU up wait
// for it; if that fails, every call answers kNoCall, so a client looking for a GPU moves on to the
// next. See drivers/gpu.md.
class Gate {
public:
  explicit Gate(base::Executor &executor) : waiting_(executor) {}

  // Serves callers through `server`, or, if null, turns them away.
  void open(Server *server) {
    server_ = server;
    decided_ = true;
    waiting_.notify();
  }

  // Returns once bring-up has decided whether callers are served. Always true.
  base::Async<bool> untilDecided() {
    while (!decided_) {
      co_await waiting_;
    }
    co_return true;
  }

  // The server once bring-up has decided, or null if callers are turned away.
  base::Async<Server *> server() {
    while (!decided_) {
      co_await waiting_;
    }
    co_return server_;
  }

private:
  Server *server_ = nullptr;
  bool decided_ = false;
  base::Waiters waiting_;
};

// The GPU class interface behind the gate, as one kind of caller reaches it: through the display's
// accelerator, whose resources may be presented, or through the gpu device, whose may not.
class Front : public rpc::Gpu::Service {
public:
  Front(Gate &gate, bool presents, Client client)
      : gate_(gate), presents_(presents), client_(std::move(client)) {}

  base::rpc::Handled capabilities(CapabilitiesContext context) override;
  base::rpc::Handled createContext(CreateContextContext context) override;
  base::rpc::Handled adopt(AdoptContext context) override;
  base::rpc::Handled powerReport(PowerReportContext context) override;
  base::rpc::Handled powerSample(PowerSampleContext context) override;

private:
  Gate &gate_;
  const bool presents_;
  const Client client_;
};

// The ways callers reach the GPU behind one gate: the gpu device's connections, each naming its
// caller as the Device Manager does, so the server can limit and blame each client, and the
// display's accelerators, which serve only programs that may open the display. Each connection's
// contexts are charged to the program that opened it, which the Device Manager passes with the
// connection.
class Connections {
public:
  using ConnectContext = rpc::DeviceProvider::Service::ConnectContext;

  explicit Connections(base::Executor &executor) : executor_(executor), gate_(executor) {}

  // Serves a DeviceProvider.connect for the class "gpu", answering it.
  void connect(ConnectContext &context);

  // The Gpu service for an accelerator a display connection asked for, whose resources present,
  // and whose contexts are charged to `payer`, the connection's. The service outlives the
  // connection if its caller keeps the accelerator.
  std::unique_ptr<rpc::Gpu::Service> accelerate(Payer payer);

  // The process a connection's memory is charged to, null if it carries none.
  static Payer payerOf(ConnectContext &context);

  Gate &gate() { return gate_; }

private:
  // A gpu connection's server and the front naming its caller, destroyed server first since it
  // refers to the front.
  struct Caller {
    std::unique_ptr<Front> front;
    std::unique_ptr<rpc::Gpu::Server> server;
  };

  base::Executor &executor_;
  Gate gate_;
  std::vector<Caller> callers_;
};
} // namespace desktop::gpuservice
