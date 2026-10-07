/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   RPC send ownership
 *   Desktop Test Suite
 **********************************************************/
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/rpc/client.h>
#include <base/rpc/message.h>
#include <base/rpc/server.h>
#include <block.capnp.h>
#include <block.rpc.h>
#include <capnp/message.h>
#include <memory>
#include <optional>
#include <string>
#include <testservice.capnp.h>
#include <testservice.rpc.h>

namespace desktop {
namespace {

struct Checks {
  int failures = 0;

  void check(bool okay, const char *message) {
    if (!okay) {
      base::logError("RPC send ownership: %s.", message);
      ++failures;
    }
  }
};

enum class FailedWrite { kClosed, kFull, kNoTransfer };

void failedWrite(Checks &checks, FailedWrite failure) {
  base::Executor executor;
  auto pair = base::Channel::create();
  auto original = base::Pageset::create(0x1000);
  base::rpc::Client transport(executor, std::move(pair.first), rpc::Block::kInterfaceId);
  rpc::Block::Client block(transport);
  transport.start();

  auto expected = SystemCallError::kAccess;
  if (failure == FailedWrite::kClosed) {
    pair.second.close();
    expected = SystemCallError::kNotFound;
  } else if (failure == FailedWrite::kFull) {
    SystemCallError status;
    do {
      status = base::channelWrite(transport.channel(), nullptr, 0, nullptr, 0);
    } while (status == SystemCallError::kSuccess);
    checks.check(status == SystemCallError::kNotReady, "could not fill the channel queue");
    expected = SystemCallError::kNotReady;
  }

  PagesetHandle supplied;
  {
    auto rights = PagesetRights::kAll;
    if (failure == FailedWrite::kNoTransfer) {
      rights = rights & ~PagesetRights::kTransfer;
    }
    auto request = block.readRequest();
    request.setCount(1);
    request.handles.buffer = original.duplicate(rights);
    supplied = request.handles.buffer.handle();
    auto sending = request.send();
    checks.check(!sending.sent(), "a failed write reported handles consumed");
    checks.check(request.handles.buffer.handle() == supplied,
                 "a failed write released the request's handle");
    checks.check(sending.await_ready(), "a failed write waited for a reply");
    auto response = sending.await_resume();
    checks.check(response.status() == expected, "a failed write returned the wrong status");
    checks.check(base::pagesetAlloc(supplied, 0, 0x1000) == SystemCallError::kSuccess,
                 "a failed write lost the supplied handle");
  }
  checks.check(base::handleClose(supplied) == SystemCallError::kBadFile,
               "the failed write's duplicate leaked after its request was destroyed");
  checks.check(base::pagesetAlloc(original.handle(), 0, 0x1000) == SystemCallError::kSuccess,
               "cleanup closed the original buffer");

  transport.stop();
  executor.drain();
  checks.check(transport.finished(), "the failed-write reader did not finish");
}

void oversizedWrite(Checks &checks) {
  base::Executor executor;
  auto pair = base::Channel::create();
  auto original = base::Pageset::create(0x1000);
  base::rpc::Client transport(executor, std::move(pair.first), rpc::Block::kInterfaceId);
  transport.start();

  PagesetHandle supplied;
  {
    auto copy = original.duplicate(PagesetRights::kAll);
    supplied = copy.handle();
    capnp::MallocMessageBuilder builder;
    builder.initRoot<::TestService::DescribeParams>().setDetail(
        std::string(base::rpc::kMaxMessageSize, 'x'));
    Handle handles[] = {supplied};
    auto sending = transport.call(0, builder, handles, 1);
    if (sending.sent()) {
      copy.release();
    }
    checks.check(!sending.sent() && copy.valid(), "encoding rejection consumed the handle");
    checks.check(sending.await_ready(), "encoding rejection waited for a reply");
    auto response = sending.await_resume();
    checks.check(response.status() == SystemCallError::kOutOfBounds,
                 "an oversized request returned the wrong status");
  }
  checks.check(base::handleClose(supplied) == SystemCallError::kBadFile,
               "encoding rejection leaked the duplicate");
  transport.stop();
  executor.drain();
}

void writtenCall(Checks &checks, bool canceled) {
  base::Executor executor;
  auto pair = base::Channel::create();
  auto original = base::Pageset::create(0x1000);
  base::rpc::Client transport(executor, std::move(pair.first), rpc::Block::kInterfaceId);
  rpc::Block::Client block(transport);
  transport.start();

  auto request = block.readRequest();
  request.setCount(1);
  request.handles.buffer = original.duplicate(PagesetRights::kAll);
  auto supplied = request.handles.buffer.handle();
  auto sending = request.send();
  checks.check(sending.sent() && !request.handles.buffer.valid(),
               "a successful write left the handle owned by the request");
  checks.check(base::handleClose(supplied) == SystemCallError::kBadFile,
               "a successful write left the source handle installed");

  base::rpc::Message incoming;
  if (incoming.receive(pair.second.handle()) == SystemCallError::kSuccess &&
      incoming.validate(rpc::Block::kInterfaceId) == base::rpc::HeaderError::kValid) {
    checks.check(incoming.handleCount() == 1, "the receiver did not obtain the buffer");
    if (incoming.handleCount() == 1) {
      auto received = PagesetHandle(static_cast<uint64_t>(incoming.handles()[0].handle));
      checks.check(base::pagesetAlloc(received, 0, 0x1000) == SystemCallError::kSuccess,
                   "the transferred buffer was unusable");
    }
    if (!canceled) {
      auto header = incoming.header();
      header.kind = base::rpc::MessageKind::kReply;
      header.flags = base::rpc::MessageFlags::kError;
      header.status = static_cast<int32_t>(SystemCallError::kOutOfBounds);
      checks.check(base::rpc::send(pair.second.handle(), header) == SystemCallError::kSuccess,
                   "the service error reply could not be written");
    }
  } else {
    checks.check(false, "the written request could not be received");
  }
  incoming.closeHandles();

  // A close without a reply cancels the pending call. A queued reply is read before peer closure.
  pair.second.close();
  executor.drain();
  checks.check(transport.finished() && sending.await_ready(), "the written call did not finish");
  auto response = sending.await_resume();
  auto expected = canceled ? SystemCallError::kCanceled : SystemCallError::kOutOfBounds;
  checks.check(response.status() == expected, "the written call returned the wrong failure");
  checks.check(sending.sent() && !request.handles.buffer.valid(),
               "a reply failure changed handle ownership");
  checks.check(base::pagesetAlloc(original.handle(), 0, 0x1000) == SystemCallError::kSuccess,
               "reply failure invalidated the original buffer");
}
// A response owns the handles its results carry, and closes any its caller leaves in it.
void unclaimedResult(Checks &checks) {
  base::Executor executor;
  auto pair = base::Channel::create();
  base::rpc::Client transport(executor, std::move(pair.first), rpc::TestService::kInterfaceId);
  rpc::TestService::Client service(transport);
  transport.start();

  auto request = service.attachRequest();
  request.setName("unclaimed");
  auto sending = request.send();

  base::rpc::Message incoming;
  if (incoming.receive(pair.second.handle()) == SystemCallError::kSuccess &&
      incoming.validate(rpc::TestService::kInterfaceId) == base::rpc::HeaderError::kValid) {
    capnp::MallocMessageBuilder builder;
    builder.initRoot<::TestService::AttachResults>().setSize(0x1000);
    rpc::TestService::AttachResultsHandles outgoing;
    outgoing.pages = base::Pageset::create(0x1000);
    Handle carried[rpc::TestService::AttachResultsHandles::kCount];
    size_t count = 0;
    outgoing.put(builder.getRoot<::TestService::AttachResults>(), carried, count);

    auto header = incoming.header();
    header.kind = base::rpc::MessageKind::kReply;
    header.flags = base::rpc::MessageFlags::kNone;
    if (base::rpc::send(pair.second.handle(), header, builder, carried, count) ==
        SystemCallError::kSuccess) {
      outgoing.release();
    } else {
      checks.check(false, "the attach reply could not be written");
    }
  } else {
    checks.check(false, "the attach call could not be received");
  }

  // A queued reply is read before peer closure.
  pair.second.close();
  executor.drain();
  checks.check(sending.await_ready(), "the attach call did not finish");

  PagesetHandle received;
  {
    auto response = sending.await_resume();
    checks.check(response.ok() && response.handles.pages.valid(),
                 "the attach reply did not carry its pageset");
    received = response.handles.pages.handle();
  }
  checks.check(base::handleClose(received) == SystemCallError::kBadFile,
               "a response leaked a result handle nobody took");
}

// The service half of failedReply: answers with a new pageset and records how that went.
class Attacher final : public rpc::TestService::Service {
public:
  base::rpc::Handled attach(AttachContext context) override {
    context.handles.pages = base::Pageset::create(0x1000);
    offered = context.handles.pages.handle();
    replied = context.reply();
    co_return;
  }

  PagesetHandle offered;
  SystemCallError replied = SystemCallError::kSuccess;
};

// A reply that cannot be written leaves its handles in the context, which closes them.
void failedReply(Checks &checks) {
  base::Executor executor;
  auto pair = base::Channel::create();
  Attacher service;
  rpc::TestService::Server server(executor, std::move(pair.second), service);

  // Written, then the caller's end closed before the service reads the call, so the reply has
  // nowhere to go.
  {
    base::rpc::Client transport(executor, std::move(pair.first), rpc::TestService::kInterfaceId);
    rpc::TestService::Client caller(transport);
    auto request = caller.attachRequest();
    request.setName("abandoned");
    checks.check(request.send().sent(), "the attach call was not written");
  }

  server.start();
  executor.drain();
  checks.check(server.finished(), "the server did not finish after its caller closed");
  checks.check(service.offered.isValid(), "the service was not called");
  checks.check(service.replied != SystemCallError::kSuccess,
               "a reply to a closed caller was written");
  checks.check(base::handleClose(service.offered) == SystemCallError::kBadFile,
               "a reply that was not written leaked its result handle");
}

// Ends the run once `channel` reports, which it does at once when its far end has closed.
base::Task stopWhenReady(base::Executor &executor, ChannelHandle channel) {
  co_await base::Awaitable(executor, channel);
  executor.stop();
}

// A server owns its channel: destroying it, or closing it first, tells the caller the connection is
// over. Closing also wakes a loop waiting on the channel, so it ends with nothing arriving.
void ownedChannel(Checks &checks) {
  base::Executor executor;
  Attacher service;

  {
    auto pair = base::Channel::create();
    {
      rpc::TestService::Server server(executor, std::move(pair.second), service);
    }

    base::rpc::Message message;
    checks.check(message.receive(pair.first.handle()) == SystemCallError::kNotFound,
                 "a destroyed server left its channel open");
  }

  auto pair = base::Channel::create();
  rpc::TestService::Server server(executor, std::move(pair.second), service);
  server.start();
  executor.drain();
  checks.check(!server.finished(), "a server finished with its caller still connected");

  // The close queued the loop's wake before this task makes its binding, and a port delivers in
  // order, so the loop has run by the time the task stops the executor. The task waits on the
  // signal the close sent the caller's end, which a read before it would consume.
  server.close();
  executor.spawn(stopWhenReady(executor, pair.first.handle()));
  executor.run();
  checks.check(server.finished(), "closing a server did not end its loop");

  base::rpc::Message message;
  checks.check(message.receive(pair.first.handle()) == SystemCallError::kNotFound,
               "closing a server left its channel open");
}

// Keeps its call to answer later, as a service waiting on other work for its caller does.
class Holder final : public rpc::TestService::Service {
public:
  base::rpc::Handled attach(AttachContext context) override {
    held.emplace(std::move(context));
    co_return;
  }

  std::optional<AttachContext> held;
};

// A server whose caller sent one attach call and closed, which `service` holds.
std::unique_ptr<rpc::TestService::Server> heldCall(Checks &checks, base::Executor &executor,
                                                   Holder &service) {
  auto pair = base::Channel::create();
  auto server =
      std::make_unique<rpc::TestService::Server>(executor, std::move(pair.second), service);
  checks.check(server->idle(), "a new server was not idle");

  {
    base::rpc::Client transport(executor, std::move(pair.first), rpc::TestService::kInterfaceId);
    rpc::TestService::Client caller(transport);
    auto request = caller.attachRequest();
    request.setName("held");
    checks.check(request.send().sent(), "the attach call was not written");
  }

  server->start();
  executor.drain();
  checks.check(server->finished(), "the server did not finish after its caller closed");
  checks.check(service.held.has_value(), "the service was not called");
  checks.check(!server->idle(), "a server whose call was still held reported idle");
  return server;
}

// A call outlives its server's loop: the server is not idle while its context exists, and a context
// whose server was destroyed fails to reply rather than reaching it.
void heldCalls(Checks &checks) {
  base::Executor executor;

  {
    Holder service;
    auto server = heldCall(checks, executor, service);
    service.held.reset();
    checks.check(server->idle(), "a server was not idle after its last call ended");
  }

  Holder service;
  auto server = heldCall(checks, executor, service);
  if (!service.held) {
    return;
  }

  server.reset();
  auto &context = *service.held;
  checks.check(context.replyTarget().server == nullptr,
               "a reply target still named a destroyed server");

  context.handles.pages = base::Pageset::create(0x1000);
  auto pages = context.handles.pages.handle();
  checks.check(context.reply() == SystemCallError::kBadFile,
               "a reply through a destroyed server did not fail");
  service.held.reset();
  checks.check(base::handleClose(pages) == SystemCallError::kBadFile,
               "a reply through a destroyed server leaked its result handle");
}
} // namespace

int testRpcHandleCleanup() {
  Checks checks;
  failedWrite(checks, FailedWrite::kClosed);
  failedWrite(checks, FailedWrite::kFull);
  failedWrite(checks, FailedWrite::kNoTransfer);
  oversizedWrite(checks);
  writtenCall(checks, false);
  writtenCall(checks, true);
  unclaimedResult(checks);
  failedReply(checks);
  ownedChannel(checks);
  heldCalls(checks);
  return checks.failures;
}
} // namespace desktop
