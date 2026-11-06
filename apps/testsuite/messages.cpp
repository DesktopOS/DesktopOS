/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Tracing a program's messages
 *   Desktop Test Suite
 **********************************************************/
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/rpc/client.h>
#include <base/rpc/message.h>
#include <base/rpc/server.h>
#include <base/trace.h>
#include <stdio.h>
#include <string.h>
#include <testservice.capnp.h>
#include <testservice.rpc.h>
#include <vector>

// A program traced for its messages marks the flows it starts and those of the calls it answers, a
// service keeps the mark on the calls it makes for one, secret messages stay marked on their way
// back, and recording changes nothing a caller sees. See library/trace.md#messages.
//
// The records themselves go to the console, which nothing here can read: run with
// --trace=messages and read them with tools/trace-report.py --messages, as library/trace.md shows.
namespace desktop {
namespace {

struct Checks {
  int failures = 0;

  void check(bool okay, const char *message) {
    if (!okay) {
      base::logError("Message tracing: %s.", message);
      ++failures;
    }
  }
};

bool marked(uint64_t flow) { return (flow & kTraceFlowCaptured) != 0; }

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

// Answers echo by making an echo call of its own, noting the flow it arrived with.
class Relay : public rpc::TestService::Service {
public:
  explicit Relay(rpc::TestService::Client &onward) : onward_(onward) {}

  base::rpc::Handled echo(EchoContext context) override {
    arrived.push_back(base::traceFlow());
    auto request = onward_.echoRequest();
    auto response = co_await request.send();
    if (!response.ok()) {
      context.fail(response.status());
      co_return;
    }
    context.reply();
  }

  std::vector<uint64_t> arrived;

private:
  rpc::TestService::Client &onward_;
};

base::Task callRelay(base::Executor &executor, rpc::TestService::Client &relay, bool &answered) {
  auto request = relay.echoRequest();
  auto response = co_await request.send();
  answered = response.ok();
  executor.stop();
}

// A hand-written echo call with the flags given, noting the reply's header.
base::Task callRaw(base::Executor &executor, base::rpc::Client &transport,
                   base::rpc::MessageFlags flags, base::rpc::MessageHeader &replied) {
  base::rpc::Builder builder;
  builder.initRoot<::TestService::EchoParams>();
  auto result = co_await transport.call(static_cast<uint16_t>(rpc::TestService::Method::kEcho),
                                        builder, nullptr, 0, nullptr, flags);
  if (result.ok()) {
    replied = result.reply().header();
  }
  executor.stop();
}

// Calls the test service in its own process, so a run with --trace=messages records both ends: a
// short echo, and one longer than a record holds.
base::Task callService(base::Executor &executor, rpc::TestService::Client &service, int &echoed) {
  static const char kText[] = "traced message";
  std::vector<uint8_t> longer(2048);
  for (size_t index = 0; index < longer.size(); ++index) {
    longer[index] = static_cast<uint8_t>(index);
  }

  const kj::ArrayPtr<const kj::byte> payloads[] = {
      kj::arrayPtr(reinterpret_cast<const kj::byte *>(kText), sizeof(kText)),
      kj::arrayPtr(longer.data(), longer.size())};
  for (auto payload : payloads) {
    auto echo = service.echoRequest();
    echo.setData(payload);
    auto reply = co_await echo.send();
    if (reply.ok() && (reply.results().getData().size() == payload.size()) &&
        !memcmp(reply.results().getData().begin(), payload.begin(), payload.size())) {
      ++echoed;
    }
  }
  executor.stop();
}

} // namespace

int useMessageTracing(SystemCallError (*openService)(const char *, base::Channel &)) {
  Checks checks;

  auto previous = base::traceCategories();
  auto messages = traceCategoryBit(TraceCategory::kMessages);
  checks.check(base::traceParseCategories("messages") == messages,
               "the messages category did not parse");

  // Following a mark needs the category; being traced needs nothing more.
  base::traceSetCategories(0);
  checks.check(!base::traceCaptures(kTraceFlowCaptured | 1),
               "a marked flow was recorded without the messages category");
  base::traceSetCategories(messages);
  checks.check(base::traceCaptures(kTraceFlowCaptured | 1) && !base::traceCaptures(1) &&
                   !base::traceCaptures(0),
               "only a marked flow should be recorded where the program is not traced");
  checks.check(!marked(base::traceNewFlow()), "a flow was marked where the program is not traced");

  base::traceSetCapturing(true);
  checks.check(base::traceCapturing() && base::traceCaptures(0) && base::traceCaptures(1),
               "a traced program did not record every message");
  checks.check(marked(base::traceNewFlow()), "a traced program's new flow was not marked");

  base::Executor executor;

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

  // A call from no flow starts a marked one, which the relay's own call carries on.
  bool answered = false;
  executor.spawn(callRelay(executor, relay, answered));
  executor.run();
  checks.check(answered, "the relayed call was not answered");
  checks.check((relayService.arrived.size() == 1) && marked(relayService.arrived[0]),
               "a traced program's call did not carry a marked flow");
  checks.check((echoer.seen.size() == 1) && (echoer.seen[0] == relayService.arrived[0]),
               "the relay's own call did not carry the marked flow on");

  // A call arriving on someone else's flow is followed too: the flow is marked as it is adopted,
  // and the reply carries the mark back. Secret calls are answered with secret replies.
  echoer.seen.clear();
  auto foreign = base::traceNewFlow() & ~kTraceFlowCaptured;
  base::rpc::MessageHeader replied = {};
  {
    base::TraceFlowScope scope(foreign);
    executor.spawn(callRaw(executor, echoTransport, base::rpc::MessageFlags::kSecret, replied));
  }
  executor.run();
  checks.check((echoer.seen.size() == 1) && (echoer.seen[0] == (foreign | kTraceFlowCaptured)),
               "an unmarked flow was not marked by a traced program");
  checks.check(replied.flow == (foreign | kTraceFlowCaptured),
               "the reply did not carry the marked flow back");
  checks.check(has(replied.flags, base::rpc::MessageFlags::kSecret),
               "a secret call's reply was not marked secret");

  replied = {};
  executor.spawn(callRaw(executor, echoTransport, base::rpc::MessageFlags::kNone, replied));
  executor.run();
  checks.check((replied.txid != 0) && !has(replied.flags, base::rpc::MessageFlags::kSecret),
               "an ordinary call's reply was marked secret");

  relayTransport.close();
  echoTransport.close();
  relayServer.close();
  echoServer.close();
  executor.drain();

  // Recording changes nothing a caller sees, over a channel to another process.
  base::Channel channel;
  if (auto status = openService("testservice", channel); status != SystemCallError::kSuccess) {
    checks.check(false, "the test service could not be reached");
  } else {
    base::rpc::Client transport(executor, std::move(channel), rpc::TestService::kInterfaceId);
    rpc::TestService::Client service(transport);
    transport.start();
    int echoed = 0;
    executor.spawn(callService(executor, service, echoed));
    executor.run();
    transport.close();
    executor.drain();
    checks.check(echoed == 2, "a traced echo did not come back unchanged");
  }

  // And through the namespace, whose services make calls of their own to answer.
  if (auto *file = fopen("/Desktop/Libraries/libbase.so", "rb")) {
    char magic[4] = {};
    checks.check((fread(magic, 1, sizeof(magic), file) == sizeof(magic)) && !memcmp(magic,
                                                                                    "\x7f"
                                                                                    "ELF",
                                                                                    4),
                 "a traced read did not read the file");
    fclose(file);
  } else {
    checks.check(false, "a traced open failed");
  }

  base::traceSetCapturing(false);
  base::traceSetCategories(previous);
  base::traceFlush();
  checks.check(!base::traceCapturing(), "the program stayed traced");
  return checks.failures;
}
} // namespace desktop
