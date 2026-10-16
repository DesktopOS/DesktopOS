/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Channel calls
 *   Desktop Test Suite
 **********************************************************/
#include <atomic>
#include <base/clock.h>
#include <base/log.h>
#include <base/system/channel.h>
#include <base/system/event.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <chrono>
#include <stdint.h>
#include <string.h>
#include <thread>
#include <vector>

// channelCall: a reply reaches the thread that made the call, by transaction ID, whatever order
// replies come in and whatever else is written to the end meanwhile. See
// common-include/base/system/channel.h.
namespace desktop {
int testChannelCall();

namespace {

int report(const char *what) {
  base::logError("Channel calls: %s.", what);
  return 1;
}

int expect(SystemCallError error, SystemCallError wanted, const char *what) {
  if (error == wanted) {
    return 0;
  }

  base::logError("Channel calls: %s returned %d, not %d.", what, static_cast<int>(error),
                 static_cast<int>(wanted));
  return 1;
}

// A call or reply: a transaction ID and a value.
struct Message {
  uint32_t txid;
  uint32_t value;
};

// Makes one call and keeps what it returned.
struct Call {
  Message sent{};
  Message reply{};
  HandleInfo handles[4] = {};
  ChannelCallArguments arguments{};
  SystemCallError status = SystemCallError::kUnexpected;

  Call(uint32_t txid, uint32_t value, size_t replyCapacity = sizeof(Message)) {
    sent = {txid, value};
    arguments.bytes = &sent;
    arguments.size = sizeof(sent);
    arguments.replyBytes = &reply;
    arguments.replySize = replyCapacity;
    arguments.replyHandles = handles;
    arguments.replyHandleCount = 4;
  }

  SystemCallError make(ChannelHandle channel, uint64_t deadline = kDeadlineNever) {
    status = base::channelCall(channel, &arguments, deadline);
    return status;
  }
};

// Reads one message from `channel`, waiting for it by polling: the test's server side is a plain
// thread with no port.
SystemCallError readOne(ChannelHandle channel, Message &message, HandleInfo *handles = nullptr,
                        size_t *count = nullptr) {
  for (;;) {
    size_t size = sizeof(message);
    size_t none = 0;
    auto status = base::channelRead(channel, &message, &size, handles, count ? count : &none);
    if (status != SystemCallError::kNotReady) {
      return status;
    }
    std::this_thread::yield();
  }
}

SystemCallError reply(ChannelHandle channel, uint32_t txid, uint32_t value,
                      const Handle *handles = nullptr, size_t count = 0) {
  Message message{txid, value};
  return base::channelWrite(channel, &message, sizeof(message), handles, count);
}

// Several threads calling through one end at once, answered in the reverse of the order the calls
// arrived, each with a value only its own call could expect.
int checkConcurrent(ChannelHandle caller, ChannelHandle server) {
  constexpr int kCallers = 4;
  int failures = 0;

  std::vector<std::thread> threads;
  Call calls[kCallers] = {{101, 0}, {102, 1}, {103, 2}, {104, 3}};
  for (int index = 0; index < kCallers; ++index) {
    threads.emplace_back([&, index] { calls[index].make(caller); });
  }

  Message received[kCallers] = {};
  for (auto &message : received) {
    failures += expect(readOne(server, message), SystemCallError::kSuccess, "reading a call");
  }

  // Something no call is waiting for, written while they all wait: it is queued, not taken.
  failures += expect(reply(server, 0, 0xfeed), SystemCallError::kSuccess, "writing a one-way");

  for (int index = kCallers - 1; index >= 0; --index) {
    auto &call = received[index];
    failures += expect(reply(server, call.txid, call.value * 10 + 7), SystemCallError::kSuccess,
                       "replying");
  }

  for (auto &thread : threads) {
    thread.join();
  }

  for (auto &call : calls) {
    if ((call.status != SystemCallError::kSuccess) || (call.reply.txid != call.sent.txid) ||
        (call.reply.value != call.sent.value * 10 + 7) || !call.arguments.written ||
        (call.arguments.replySize != sizeof(Message)) || call.arguments.replyHandleCount) {
      base::logError("Channel calls: call %u returned %d with %u for %u (written %u).",
                     call.sent.txid, static_cast<int>(call.status), call.reply.value,
                     call.reply.txid, call.arguments.written);
      ++failures;
    }
  }

  Message queued{};
  size_t size = sizeof(queued);
  size_t count = 0;
  if ((base::channelRead(caller, &queued, &size, nullptr, &count) != SystemCallError::kSuccess) ||
      (queued.value != 0xfeed)) {
    failures += report("a message that answered no call was not queued");
  }
  size = sizeof(queued);
  if (base::channelRead(caller, &queued, &size, nullptr, &count) != SystemCallError::kNotReady) {
    failures += report("a reply was queued as well as delivered");
  }

  return failures;
}

// A handle in a reply is installed in the caller's table.
int checkHandles(ChannelHandle caller, ChannelHandle server) {
  int failures = 0;
  Call call(201, 5);
  std::thread calling([&] { call.make(caller); });

  Message received{};
  failures += expect(readOne(server, received), SystemCallError::kSuccess, "reading a call");

  EventHandle mine;
  EventHandle theirs;
  failures += expect(base::eventCreate(&mine, &theirs), SystemCallError::kSuccess, "an event");
  Handle sent[] = {theirs};
  failures += expect(reply(server, received.txid, 6, sent, 1), SystemCallError::kSuccess,
                     "replying with a handle");
  calling.join();

  failures += expect(call.status, SystemCallError::kSuccess, "a call answered with a handle");
  if ((call.arguments.replyHandleCount != 1) || (call.handles[0].type != ObjectType::kEvent)) {
    failures += report("a reply's handle did not arrive");
  } else {
    (void)base::handleClose(call.handles[0].handle);
  }
  (void)base::handleClose(mine);
  return failures;
}

// A reply too large for the room offered fails the call with the sizes it needed.
int checkTooSmall(ChannelHandle caller, ChannelHandle server) {
  int failures = 0;
  Call call(301, 0, sizeof(uint32_t));
  std::thread calling([&] { call.make(caller); });

  Message received{};
  failures += expect(readOne(server, received), SystemCallError::kSuccess, "reading a call");
  failures += expect(reply(server, received.txid, 1), SystemCallError::kSuccess, "replying");
  calling.join();

  failures += expect(call.status, SystemCallError::kBufferTooSmall, "a call with too little room");
  if (call.arguments.replySize != sizeof(Message)) {
    failures += report("a call with too little room did not say how much it needed");
  }
  return failures;
}

// A call whose deadline passes stops waiting, and its reply is discarded when it comes rather than
// queued.
int checkDeadline(ChannelHandle caller, ChannelHandle server) {
  int failures = 0;
  Call call(401, 0);
  auto deadline = base::systemDeadline(base::deadlineAfter(std::chrono::milliseconds(20)));
  failures +=
      expect(call.make(caller, deadline), SystemCallError::kTimedOut, "a call not answered");
  if (!call.arguments.written) {
    failures += report("a call that timed out was not reported written");
  }

  Message received{};
  failures += expect(readOne(server, received), SystemCallError::kSuccess, "reading a call");
  failures += expect(reply(server, received.txid, 1), SystemCallError::kSuccess, "replying late");

  Message queued{};
  size_t size = sizeof(queued);
  size_t count = 0;
  if (base::channelRead(caller, &queued, &size, nullptr, &count) != SystemCallError::kNotReady) {
    failures += report("a late reply was queued");
  }
  return failures;
}

// Calls that cannot be made fail without writing anything.
int checkRefused(ChannelHandle caller, ChannelHandle server) {
  int failures = 0;

  Call unnumbered(0, 0);
  failures += expect(unnumbered.make(caller), SystemCallError::kInvalid, "a call with no ID");
  if (unnumbered.arguments.written) {
    failures += report("a call with no ID was written");
  }

  Call shortCall(501, 0);
  shortCall.arguments.size = 2;
  failures +=
      expect(shortCall.make(caller), SystemCallError::kInvalid, "a call too short for an ID");

  Message stray{};
  size_t size = sizeof(stray);
  size_t count = 0;
  if (base::channelRead(server, &stray, &size, nullptr, &count) != SystemCallError::kNotReady) {
    failures += report("a refused call was written");
  }
  return failures;
}

// The far end closing while a call waits ends the call, and a call to a closed end is never
// written.
int checkPeerClosed() {
  int failures = 0;
  ChannelHandle caller;
  ChannelHandle server;
  failures += expect(base::channelCreate(&caller, &server), SystemCallError::kSuccess, "a channel");

  Call call(601, 0);
  std::thread calling([&] { call.make(caller); });
  Message received{};
  failures += expect(readOne(server, received), SystemCallError::kSuccess, "reading a call");
  (void)base::handleClose(server);
  calling.join();

  failures += expect(call.status, SystemCallError::kPeerClosed, "a call whose peer closed");
  if (!call.arguments.written) {
    failures += report("a call whose peer closed after reading it was not reported written");
  }

  Call late(602, 0);
  failures += expect(late.make(caller), SystemCallError::kPeerClosed, "a call to a closed peer");
  if (late.arguments.written) {
    failures += report("a call to a closed peer was reported written");
  }

  (void)base::handleClose(caller);
  return failures;
}
} // namespace

int testChannelCall() {
  ChannelHandle caller;
  ChannelHandle server;
  if (base::channelCreate(&caller, &server) != SystemCallError::kSuccess) {
    return report("creating a channel failed");
  }

  int failures = 0;
  failures += checkConcurrent(caller, server);
  failures += checkHandles(caller, server);
  failures += checkTooSmall(caller, server);
  failures += checkDeadline(caller, server);
  failures += checkRefused(caller, server);
  (void)base::handleClose(caller);
  (void)base::handleClose(server);

  failures += checkPeerClosed();
  return failures;
}
} // namespace desktop
