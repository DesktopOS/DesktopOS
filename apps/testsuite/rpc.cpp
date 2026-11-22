/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   RPC send ownership
 *   Desktop Test Suite
 **********************************************************/
#include <base/channel.h>
#include <base/event.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/rpc/client.h>
#include <base/rpc/message.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/waiters.h>
#include <capnp/message.h>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <testservice.capnp.h>
#include <testservice.rpc.h>

namespace desktop {
namespace {

struct Checks {
  int failures = 0;

  bool check(bool okay, const char *message) {
    if (!okay) {
      base::logError("RPC send ownership: %s.", message);
      ++failures;
    }
    return okay;
  }
};

enum class FailedWrite { kClosed, kNoTransfer };

void failedWrite(Checks &checks, FailedWrite failure) {
  base::Executor executor;
  auto pair = base::Channel::create();
  auto original = base::Pageset::create(0x1000);
  base::rpc::Client transport(executor, std::move(pair.first), rpc::TestService::kInterfaceId);
  rpc::TestService::Client service(transport);
  transport.start();

  auto expected = SystemCallError::kAccessDenied;
  if (failure == FailedWrite::kClosed) {
    pair.second.close();
    expected = SystemCallError::kPeerClosed;
  }

  PagesetHandle supplied;
  {
    // Every right a pageset created without kPagesetRevocable has.
    auto rights = PagesetRights::kAll & ~PagesetRights::kRevoke;
    if (failure == FailedWrite::kNoTransfer) {
      rights = rights & ~PagesetRights::kTransfer;
    }
    auto request = service.keepRequest();
    request.handles.pages = original.duplicate(rights);
    supplied = request.handles.pages.handle();
    auto sending = request.send();
    checks.check(!sending.sent(), "a failed write reported handles consumed");
    checks.check(request.handles.pages.handle() == supplied,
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
  base::rpc::Client transport(executor, std::move(pair.first), rpc::TestService::kInterfaceId);
  transport.start();

  PagesetHandle supplied;
  {
    auto copy = original.duplicate();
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
  base::rpc::Client transport(executor, std::move(pair.first), rpc::TestService::kInterfaceId);
  rpc::TestService::Client service(transport);
  transport.start();

  auto request = service.keepRequest();
  request.handles.pages = original.duplicate();
  auto supplied = request.handles.pages.handle();
  auto sending = request.send();
  checks.check(sending.sent() && !request.handles.pages.valid(),
               "a successful write left the handle owned by the request");
  checks.check(base::handleClose(supplied) == SystemCallError::kBadFile,
               "a successful write left the source handle installed");

  base::rpc::Message incoming;
  if (incoming.receive(pair.second.handle()) == SystemCallError::kSuccess &&
      incoming.validate(rpc::TestService::kInterfaceId) == base::rpc::HeaderError::kValid) {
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
  checks.check(sending.sent() && !request.handles.pages.valid(),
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

  // This thread plays the service, and reads the call without waiting in the executor, which is
  // where a call is otherwise written (library/executor.md#replying-and-waiting).
  base::Executor::flushWrites();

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
    context.reply();
    co_return;
  }

  PagesetHandle offered;
};

// A reply that cannot be written has its handles closed, when the write it was left for finds the
// caller gone.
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
  checks.check(base::handleClose(service.offered) == SystemCallError::kBadFile,
               "a reply that was not written leaked its result handle");
}

// The service half of carriedLists: hands back what it was given, saying what each one is.
class Carrier final : public rpc::TestService::Service {
public:
  base::rpc::Handled carry(CarryContext context) override {
    auto &given = context.paramHandles.given;
    auto types = context.results().initTypes(static_cast<unsigned>(given.size()));
    for (unsigned at = 0; at < given.size(); ++at) {
      auto handle = given[at].take();
      types.set(at, handle.valid() ? static_cast<uint32_t>(handle.info().type) : 0);
      context.handles.returned.emplace_back(std::move(handle));
    }
    context.reply();
    co_return;
  }
};

base::Task awaitCarry(base::Executor &executor, rpc::TestService::CarrySend sending,
                      rpc::TestService::CarryResponse &response) {
  response = co_await sending;
  executor.stop();
}

// A list of handles of any kind arrives in order with its absent elements, and one longer than a
// message can carry is refused before anything is written, leaving the caller its handles.
void carriedLists(Checks &checks) {
  base::Executor executor;
  auto pair = base::Channel::create();
  Carrier service;
  rpc::TestService::Server server(executor, std::move(pair.second), service);
  server.start();

  base::rpc::Client transport(executor, std::move(pair.first), rpc::TestService::kInterfaceId);
  rpc::TestService::Client caller(transport);
  transport.start();

  auto channel = base::Channel::create();
  auto pages = base::Pageset::create(0x1000);
  auto event = base::Event::create().first;
  const uint64_t ids[] = {channel.first.id(), pages.id(), event.id()};

  auto request = caller.carryRequest();
  request.handles.given.emplace_back(base::OwnedHandle(channel.first.release()));
  request.handles.given.emplace_back();
  request.handles.given.emplace_back(base::OwnedHandle(pages.release()));
  request.handles.given.emplace_back(base::OwnedHandle(event.release()));

  rpc::TestService::CarryResponse response;
  executor.spawn(awaitCarry(executor, request.send(), response));
  executor.run();

  const ObjectType wanted[] = {ObjectType::kChannel, ObjectType::kNone, ObjectType::kPageset,
                               ObjectType::kEvent};
  auto &returned = response.handles.returned;
  if (checks.check(response.ok() && (returned.size() == 4) &&
                       (response.results().getTypes().size() == 4),
                   "a list of handles did not come back whole")) {
    for (unsigned at = 0; at < 4; ++at) {
      checks.check(response.results().getTypes()[at] == static_cast<uint32_t>(wanted[at]),
                   "a carried handle arrived as the wrong kind");
    }
    checks.check(!returned[1].valid(), "an absent element arrived as a handle");
    checks.check((base::HandleRef(returned[0].handle()).info().id == ids[0]) &&
                     (base::HandleRef(returned[2].handle()).info().id == ids[1]) &&
                     (base::HandleRef(returned[3].handle()).info().id == ids[2]),
                 "a list of handles came back out of order");
  }

  // One more than a message carries.
  auto oversized = caller.carryRequest();
  for (size_t at = 0; at <= base::rpc::kMaxMessageHandles; ++at) {
    oversized.handles.given.emplace_back(base::OwnedHandle(base::Event::create().first.release()));
  }
  auto first = oversized.handles.given[0].handle();
  auto refused = oversized.send();
  checks.check(!refused.sent() && oversized.handles.given[0].valid(),
               "a list of handles too long for a message was written");
  checks.check(refused.await_ready() &&
                   (refused.await_resume().status() == SystemCallError::kOutOfBounds),
               "a list of handles too long for a message failed with the wrong status");
  oversized.handles.given.clear();
  checks.check(base::handleClose(first) == SystemCallError::kBadFile,
               "a refused list of handles was not closed with its request");

  transport.stop();
  server.stop();
  executor.drain();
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
    checks.check(message.receive(pair.first.handle()) == SystemCallError::kPeerClosed,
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
  checks.check(message.receive(pair.first.handle()) == SystemCallError::kPeerClosed,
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
// Writes empty messages until the channel refuses one for room, and returns how many fit. The
// server drops them, since they have no header.
int fill(ChannelHandle channel) {
  int written = 0;
  while ((base::channelWrite(channel, nullptr, 0, nullptr, 0) == SystemCallError::kSuccess) &&
         (written < 100000)) {
    ++written;
  }
  return written;
}

// Answers attach with a new pageset and keep by checking the pageset it was given, counting both.
class Counter final : public rpc::TestService::Service {
public:
  base::rpc::Handled attach(AttachContext context) override {
    context.handles.pages = base::Pageset::create(0x1000);
    context.results().setSize(++attached);
    (void)context.reply();
    if (attachedHook) {
      attachedHook();
    }
    co_return;
  }

  base::rpc::Handled keep(KeepContext context) override {
    kept += context.paramHandles.pages.valid() ? 1 : 0;
    (void)context.reply();
    co_return;
  }

  uint64_t attached = 0;
  int kept = 0;
  std::function<void()> attachedHook;
};

// Ends a run after a while, for a check that something does not happen.
base::Task stopAfter(base::Executor &executor, base::Timer &timer, uint64_t microseconds) {
  timer.setAfter(std::chrono::microseconds(microseconds));
  (void)co_await base::Awaitable(executor, timer.handle());
  executor.stop();
}

struct Progress {
  explicit Progress(base::Executor &executor) : changed(executor) {}

  int answered = 0;
  int failed = 0;
  base::Waiters changed;
};

base::Task attachOnce(rpc::TestService::Client &caller, Progress &progress) {
  auto request = caller.attachRequest();
  request.setName("waiting");
  auto response = co_await request.send();
  if (response.ok() && response.handles.pages.valid()) {
    ++progress.answered;
  } else {
    ++progress.failed;
  }
  progress.changed.notify();
}

base::Task stopWhenAnswered(base::Executor &executor, Progress &progress, int calls) {
  while ((progress.answered + progress.failed) < calls) {
    co_await progress.changed;
  }
  executor.stop();
}

// Calls made while the channel to the service is full wait for room rather than failing: each
// counts as written, a handle in one reaches the service, and every one is answered once the
// service reads.
void callsWaitForRoom(Checks &checks) {
  constexpr int kCalls = 300;
  base::Executor executor;
  auto pair = base::Channel::create();
  Counter service;
  rpc::TestService::Server server(executor, std::move(pair.second), service);
  base::rpc::Client transport(executor, std::move(pair.first), rpc::TestService::kInterfaceId);
  rpc::TestService::Client caller(transport);
  transport.start();

  checks.check(fill(transport.channel()) > 0, "the channel to the service could not be filled");

  auto original = base::Pageset::create(0x1000);
  auto keep = caller.keepRequest();
  keep.handles.pages = original.duplicate();
  auto keeping = keep.send();
  checks.check(keeping.sent() && !keep.handles.pages.valid(),
               "a call kept for a full channel did not count as written");
  checks.check(!keeping.await_ready(), "a call kept for a full channel was answered at once");

  Progress progress(executor);
  for (int call = 0; call < kCalls; ++call) {
    executor.spawn(attachOnce(caller, progress));
  }

  executor.spawn(stopWhenAnswered(executor, progress, kCalls));
  server.start();
  executor.run();

  checks.check(progress.answered == kCalls, "not every call made on a full channel was answered");
  checks.check(progress.failed == 0, "a call made on a full channel failed");
  checks.check(service.attached == kCalls, "the service did not see every call");
  checks.check(service.kept == 1, "a kept call's handle did not reach the service");
  checks.check(keeping.await_ready() && keeping.await_resume().ok(),
               "the kept call was not answered");

  transport.close();
  server.close();
  executor.drain();
}

// Sends one attach call directly, as a caller that never reads its replies would.
SystemCallError rawAttach(ChannelHandle channel, uint32_t txid) {
  base::rpc::Builder builder;
  builder.initRoot<::TestService::AttachParams>().setName("stalled");

  base::rpc::MessageHeader header = {};
  header.magic = base::rpc::kMagic;
  header.txid = txid;
  header.interfaceId = rpc::TestService::kInterfaceId;
  header.ordinal = static_cast<uint16_t>(rpc::TestService::Method::kAttach);
  header.kind = base::rpc::MessageKind::kCall;
  header.flags = base::rpc::MessageFlags::kNone;
  return base::rpc::send(channel, header, builder, nullptr, 0);
}

// Reads every reply waiting, closing the pagesets they carry, and returns how many there were.
int readReplies(ChannelHandle channel) {
  int replies = 0;
  base::rpc::Message message;
  while (message.receive(channel) == SystemCallError::kSuccess) {
    ++replies;
    message.closeHandles();
  }
  return replies;
}

// A caller that does not read its replies stops being served once its channel is full, with two
// replies kept, and is served again from where it stopped once it reads.
void stalledCaller(Checks &checks) {
  constexpr int kMore = 20;
  base::Executor executor;
  auto pair = base::Channel::create();
  Counter service;
  rpc::TestService::Server server(executor, std::move(pair.second), service);

  // As many calls as the channel holds, each answered while the replies still fit.
  uint32_t sent = 0;
  while (rawAttach(pair.first.handle(), sent + 1) == SystemCallError::kSuccess) {
    ++sent;
  }
  service.attachedHook = [&] {
    if (service.attached == sent) {
      executor.stop();
    }
  };
  server.start();
  executor.run();
  checks.check(service.attached == sent, "the service did not answer a full channel of calls");

  // The replies now fill the caller's channel. More calls get two answers, the first found full
  // only when the second is written and both kept, and the rest wait unread.
  service.attachedHook = {};
  for (int call = 0; call < kMore; ++call) {
    checks.check(rawAttach(pair.first.handle(), ++sent) == SystemCallError::kSuccess,
                 "a call after the replies filled the channel could not be sent");
  }
  auto timer = base::Timer::create();
  executor.spawn(stopAfter(executor, timer, 200'000));
  executor.run();
  checks.check(service.attached == (sent - kMore + 2),
               "the service kept reading calls from a caller that read none of its replies");

  // Reading the replies lets the kept ones through and the rest be served.
  auto replies = readReplies(pair.first.handle());
  service.attachedHook = [&] {
    if (service.attached == sent) {
      executor.stop();
    }
  };
  executor.run();
  replies += readReplies(pair.first.handle());
  checks.check(service.attached == sent, "a caller that caught up was not served again");
  checks.check(replies == static_cast<int>(sent), "a reply was lost while the caller stalled");

  server.close();
  executor.drain();
}

base::Task awaitKeep(base::Executor &executor, rpc::TestService::KeepSend sending,
                     SystemCallError &status) {
  auto response = co_await sending;
  status = response.status();
  executor.stop();
}

// A call kept for a full channel whose reader goes away is never written: its handle is closed,
// and the call fails rather than waiting forever.
void keptHandlesClosed(Checks &checks) {
  base::Executor executor;
  auto pair = base::Channel::create();
  base::rpc::Client transport(executor, std::move(pair.first), rpc::TestService::kInterfaceId);
  rpc::TestService::Client caller(transport);
  transport.start();
  checks.check(fill(transport.channel()) > 0, "the channel could not be filled");

  auto original = base::Pageset::create(0x1000);
  auto keep = caller.keepRequest();
  keep.handles.pages = original.duplicate();
  auto supplied = keep.handles.pages.handle();
  auto sending = keep.send();
  checks.check(sending.sent(), "a call kept for a full channel did not count as written");

  auto status = SystemCallError::kSuccess;
  executor.spawn(awaitKeep(executor, std::move(sending), status));
  pair.second.close();
  executor.run();

  // The outbox's writer may still be queued behind the call it failed.
  executor.drain();

  checks.check(status == SystemCallError::kCanceled,
               "a kept call whose reader closed did not fail as canceled");
  checks.check(base::handleClose(supplied) == SystemCallError::kBadFile,
               "a kept call that was never written leaked its handle");
}

base::rpc::MessageHeader keptCall(uint32_t txid) {
  base::rpc::MessageHeader header = {};
  header.magic = base::rpc::kMagic;
  header.txid = txid;
  header.interfaceId = rpc::TestService::kInterfaceId;
  header.ordinal = static_cast<uint16_t>(rpc::TestService::Method::kKeep);
  header.kind = base::rpc::MessageKind::kCall;
  header.flags = base::rpc::MessageFlags::kNone;
  return header;
}

// What an outbox reported. The first report sends one more message through the same outbox, as a
// server answers a reply that failed with an error reply.
struct Reported {
  base::rpc::Outbox *outbox = nullptr;
  uint32_t txids[2] = {};
  SystemCallError statuses[2] = {};
  int count = 0;
};

void recordFailure(void *state, const base::rpc::MessageHeader &header, SystemCallError status) {
  auto &reported = *static_cast<Reported *>(state);
  if (reported.count < 2) {
    reported.txids[reported.count] = header.txid;
    reported.statuses[reported.count] = status;
  }

  if (++reported.count == 1) {
    (void)reported.outbox->send(keptCall(header.txid + 1), base::rpc::Outbox::Limit::kNone);
  }
}

// A message kept for a full channel is reported as failed, with its handles closed, when its writer
// cannot wait for room, rather than dropped where its caller would wait forever. So is a message
// sent from the report. A handle without kObserve stands in for a binding the kernel refuses, as it
// does with kNoMemory when memory is short.
void unwaitableKept(Checks &checks) {
  base::Executor executor;
  auto pair = base::Channel::create();
  auto writing = pair.first.duplicate(ChannelRights::kWrite);
  checks.check(fill(writing.handle()) > 0, "the channel could not be filled");

  base::rpc::Outbox outbox(executor, writing.handle());
  Reported reported;
  reported.outbox = &outbox;
  outbox.onFailure(&recordFailure, &reported);

  auto original = base::Pageset::create(0x1000);
  auto copy = original.duplicate();
  auto supplied = copy.handle();
  Handle handles[] = {supplied};
  base::rpc::Builder builder;
  builder.initRoot<::TestService::KeepParams>();
  auto status = outbox.send(keptCall(1), builder, handles, 1, base::rpc::Outbox::Limit::kNone);
  if (!checks.check(status == SystemCallError::kSuccess,
                    "a message for a full channel was not kept")) {
    return;
  }
  copy.release();

  executor.drain();

  checks.check(reported.count == 2, "an unwaitable outbox did not report each message once");
  checks.check((reported.txids[0] == 1) && (reported.txids[1] == 2),
               "an unwaitable outbox reported the wrong messages");
  checks.check((reported.statuses[0] == SystemCallError::kAccessDenied) &&
                   (reported.statuses[1] == SystemCallError::kAccessDenied),
               "an unwaitable outbox did not report why it could not wait");
  checks.check(outbox.empty(), "an unwaitable outbox still held messages");
  checks.check(base::handleClose(supplied) == SystemCallError::kBadFile,
               "a message an unwaitable outbox refused leaked its handle");
}
} // namespace

int testRpcHandleCleanup() {
  Checks checks;
  failedWrite(checks, FailedWrite::kClosed);
  failedWrite(checks, FailedWrite::kNoTransfer);
  oversizedWrite(checks);
  writtenCall(checks, false);
  writtenCall(checks, true);
  unclaimedResult(checks);
  failedReply(checks);
  ownedChannel(checks);
  heldCalls(checks);
  callsWaitForRoom(checks);
  stalledCaller(checks);
  keptHandlesClosed(checks);
  unwaitableKept(checks);
  carriedLists(checks);
  return checks.failures;
}
} // namespace desktop
