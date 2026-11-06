/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Flows through RPC
 *   Desktop Test Suite
 **********************************************************/
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/rpc/client.h>
#include <base/rpc/message.h>
#include <base/rpc/server.h>
#include <base/trace.h>
#include <testservice.capnp.h>
#include <testservice.rpc.h>
#include <vector>

// A flow reaches a service in the call's header, the service's handler keeps it across its awaits
// while other calls' handlers run between them, the calls it makes carry it on, and the reply
// carries it back. A call from a thread with no flow carries none unless round trips are traced,
// when it starts one. See library/trace.md#flows.
namespace desktop {
namespace {

struct Checks {
  int failures = 0;

  void check(bool okay, const char *message) {
    if (!okay) {
      base::logError("RPC flows: %s.", message);
      ++failures;
    }
  }
};

// Answers echo with nothing, noting the flow each call arrived with.
class Echoer : public rpc::TestService::Service {
public:
  base::rpc::Handled echo(EchoContext context) override {
    seen.push_back(base::traceFlow());
    context.reply();
    co_return;
  }

  std::vector<uint64_t> seen;
};

// Answers echo by making an echo call of its own, noting its flow as each call arrives and again
// once its own call is answered, by which time the other call's handler has run.
class Relay : public rpc::TestService::Service {
public:
  explicit Relay(rpc::TestService::Client &onward) : onward_(onward) {}

  base::rpc::Handled echo(EchoContext context) override {
    arrived.push_back(base::traceFlow());
    auto request = onward_.echoRequest();
    auto response = co_await request.send();
    resumed.push_back(base::traceFlow());
    if (!response.ok()) {
      context.fail(response.status());
      co_return;
    }
    context.reply();
    co_return;
  }

  std::vector<uint64_t> arrived;
  std::vector<uint64_t> resumed;

private:
  rpc::TestService::Client &onward_;
};

struct Caller {
  int answered = 0;
  std::vector<uint64_t> after;
};

base::Task callRelay(base::Executor &executor, rpc::TestService::Client &relay, Caller &caller,
                     int calls) {
  auto request = relay.echoRequest();
  auto response = co_await request.send();
  caller.answered += response.ok() ? 1 : 0;
  caller.after.push_back(base::traceFlow());
  if (static_cast<int>(caller.after.size()) == calls) {
    executor.stop();
  }
}

base::Task callRaw(base::Executor &executor, base::rpc::Client &transport, uint64_t &replied) {
  base::rpc::Builder builder;
  builder.initRoot<::TestService::EchoParams>();
  auto result =
      co_await transport.call(static_cast<uint16_t>(rpc::TestService::Method::kEcho), builder);
  replied = result.ok() ? result.reply().header().flow : ~uint64_t{0};
  executor.stop();
}

bool contains(const std::vector<uint64_t> &values, uint64_t wanted) {
  for (auto value : values) {
    if (value == wanted) {
      return true;
    }
  }
  return false;
}

} // namespace

int useFlows() {
  Checks checks;
  base::Executor executor;

  // A caller, the relay and the echoer it calls, each pair joined by a channel, on one executor.
  auto echoChannel = base::Channel::create();
  Echoer echoer;
  rpc::TestService::Server echoServer(executor, std::move(echoChannel.second), echoer);
  base::rpc::Client echoTransport(executor, std::move(echoChannel.first),
                                  rpc::TestService::kInterfaceId);
  rpc::TestService::Client onward(echoTransport);

  auto relayChannel = base::Channel::create();
  Relay relayService(onward);
  rpc::TestService::Server relayServer(executor, std::move(relayChannel.second), relayService);
  base::rpc::Client relayTransport(executor, std::move(relayChannel.first),
                                   rpc::TestService::kInterfaceId);
  rpc::TestService::Client relay(relayTransport);

  echoServer.start();
  echoTransport.start();
  relayServer.start();
  relayTransport.start();

  // Two calls under different flows, outstanding at once: each relay handler suspends on its own
  // call while the other runs.
  auto previous = base::traceCategories();
  base::traceSetCategories(0);
  auto first = base::traceNewFlow();
  auto second = base::traceNewFlow();
  Caller caller;
  {
    base::TraceFlowScope scope(first);
    executor.spawn(callRelay(executor, relay, caller, 2));
  }
  {
    base::TraceFlowScope scope(second);
    executor.spawn(callRelay(executor, relay, caller, 2));
  }
  checks.check(base::traceFlow() == 0, "a flow scope did not restore the flow before it");

  executor.run();

  checks.check(caller.answered == 2, "the relayed calls were not both answered");
  checks.check((relayService.arrived.size() == 2) && contains(relayService.arrived, first) &&
                   contains(relayService.arrived, second),
               "the relay did not see each call's flow as it arrived");
  checks.check((relayService.resumed.size() == 2) && (relayService.resumed[0] != 0) &&
                   (relayService.resumed[0] != relayService.resumed[1]) &&
                   contains(relayService.resumed, first) && contains(relayService.resumed, second),
               "a relay handler had another's flow once its own call was answered");
  checks.check((echoer.seen.size() == 2) && contains(echoer.seen, first) &&
                   contains(echoer.seen, second),
               "the relay's own calls did not carry the flows it was serving");
  checks.check((caller.after.size() == 2) && contains(caller.after, first) &&
                   contains(caller.after, second),
               "a caller had another's flow once its call was answered");
  checks.check(base::traceFlow() == 0, "the executor left a coroutine's flow on the thread");

  // A reply carries its call's flow back.
  uint64_t replied = 0;
  {
    base::TraceFlowScope scope(first);
    executor.spawn(callRaw(executor, echoTransport, replied));
  }
  executor.run();
  checks.check(replied == first, "a reply did not carry its call's flow");

  // With nothing traced, a call from no flow carries none; with round trips traced, it starts one,
  // and a service given none starts its own for the handler.
  echoer.seen.clear();
  executor.spawn(callRaw(executor, echoTransport, replied));
  executor.run();
  checks.check((echoer.seen.size() == 1) && (echoer.seen[0] == 0) && (replied == 0),
               "an untraced call from no flow carried one");

  base::traceSetCategories(traceCategoryBit(TraceCategory::kRpc));
  echoer.seen.clear();
  executor.spawn(callRaw(executor, echoTransport, replied));
  executor.run();
  base::traceSetCategories(previous);
  base::traceFlush();
  checks.check((echoer.seen.size() == 1) && (echoer.seen[0] != 0) && (replied == echoer.seen[0]),
               "a traced call from no flow did not start one");

  relayTransport.close();
  echoTransport.close();
  relayServer.close();
  echoServer.close();
  executor.drain();
  return checks.failures;
}
} // namespace desktop
