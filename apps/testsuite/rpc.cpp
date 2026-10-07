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
#include <block.capnp.h>
#include <block.rpc.h>
#include <capnp/message.h>
#include <string>
#include <testservice.capnp.h>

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
  base::rpc::Client transport(executor, pair.first.handle(), rpc::Block::kInterfaceId);
  rpc::Block::Client block(transport);
  transport.start();

  auto expected = SystemCallError::kAccess;
  if (failure == FailedWrite::kClosed) {
    pair.second.close();
    expected = SystemCallError::kNotFound;
  } else if (failure == FailedWrite::kFull) {
    SystemCallError status;
    do {
      status = base::channelWrite(pair.first.handle(), nullptr, 0, nullptr, 0);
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
  base::rpc::Client transport(executor, pair.first.handle(), rpc::Block::kInterfaceId);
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
  base::rpc::Client transport(executor, pair.first.handle(), rpc::Block::kInterfaceId);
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
} // namespace

int testRpcHandleCleanup() {
  Checks checks;
  failedWrite(checks, FailedWrite::kClosed);
  failedWrite(checks, FailedWrite::kFull);
  failedWrite(checks, FailedWrite::kNoTransfer);
  oversizedWrite(checks);
  writtenCall(checks, false);
  writtenCall(checks, true);
  return checks.failures;
}
} // namespace desktop
