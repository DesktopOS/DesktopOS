/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   GPU service connections
 *   Desktop Drivers
 **********************************************************/
#include "connections.h"

#include <algorithm>
#include <base/process.h>
#include <device.capnp.h>
#include <string_view>

namespace desktop::gpuservice {
namespace {

// The `devices` scope of a program that runs a virtual machine and passes its contexts on, which
// only VmManager gives its workers.
constexpr std::string_view kGuestScope = "gpu-guest";
} // namespace

base::rpc::Handled Front::capabilities(CapabilitiesContext context) {
  auto *server = co_await gate_.server();
  if (!server) {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }
  server->capabilities(std::move(context), client_.display);
}

base::rpc::Handled Front::createContext(CreateContextContext context) {
  auto *server = co_await gate_.server();
  if (!server) {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }
  server->createContext(std::move(context), presents_, client_);
}

base::rpc::Handled Front::adopt(AdoptContext context) {
  auto *server = co_await gate_.server();
  if (!server) {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }
  server->adopt(std::move(context), presents_);
}

base::rpc::Handled Front::powerReport(PowerReportContext context) {
  auto *server = co_await gate_.server();
  if (!server) {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }
  server->powerReport(std::move(context));
}

base::rpc::Handled Front::powerSample(PowerSampleContext context) {
  auto *server = co_await gate_.server();
  if (!server) {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }
  server->powerSample(std::move(context));
}

void Connections::connect(ConnectContext &context) {
  // A GPU call can wait for bring-up, so a server goes once idle too.
  std::erase_if(callers_, [](const Caller &caller) {
    return caller.server->finished() && caller.server->idle();
  });
  Client client{.session = context.params().getSession(),
                .application = context.params().getApplication().cStr(),
                .payer = payerOf(context)};
  for (auto scope : context.params().getScopes()) {
    client.display = client.display || (std::string_view(scope.cStr()) == "display");
    client.guest = client.guest || (std::string_view(scope.cStr()) == kGuestScope);
  }
  Caller caller;
  caller.front = std::make_unique<Front>(gate_, false, std::move(client));
  caller.server = std::make_unique<rpc::Gpu::Server>(executor_, context.paramHandles.client.take(),
                                                     *caller.front);
  caller.server->start();
  callers_.push_back(std::move(caller));
  context.reply();
}

std::unique_ptr<rpc::Gpu::Service> Connections::accelerate(Payer payer) {
  return std::make_unique<Front>(gate_, true, Client{.display = true, .payer = std::move(payer)});
}

Payer Connections::payerOf(ConnectContext &context) {
  base::Process payer(context.paramHandles.payer.take());
  return payer.valid() ? std::make_shared<const base::Process>(std::move(payer)) : nullptr;
}
} // namespace desktop::gpuservice
