/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   RPC server
 *   Desktop Base Library
 **********************************************************/
#include <base/error.h>
#include <base/rpc/server.h>
#include <base/trace.h>
#include <exception>
#include <utility>

namespace desktop::base::rpc {

void Handled::promise_type::unhandled_exception() noexcept {
  // No server to answer on, so there is nothing to send: the handler's arguments named none, or it
  // has been destroyed.
  if (server_.get() == nullptr) {
    return;
  }

  // The status the caller receives. A handler that threw produced no results, so only a status is
  // sent.
  //
  // kInvalid unless base::errorOf recognizes the exception, as it does for a failed system call
  // raised through <base/object.h>. That failure is the better answer: a caller whose request the
  // service could not allocate for should get kNoMemory, not be told the request was wrong.
  //
  // Anything else, notably kj::Exception for a payload that will not decode, stays kInvalid, which
  // is the correct answer for that case.
  auto status = SystemCallError::kInvalid;

  // Rethrown rather than read with std::current_exception, which would allocate on a path that has
  // already failed.
  try {
    throw;
  } catch (const std::exception &thrown) {
    if (auto reported = errorOf(thrown); reported != SystemCallError::kUnexpected) {
      status = reported;
    }
  } catch (...) {
    status = SystemCallError::kInvalid;
  }

  MessageHeader header = {};
  header.txid = txid_;
  header.ordinal = ordinal_;
  header.flow = flow_;

  server_.fail(header, status);
}

Arrival::Arrival(Message &message, const char *name) : previous_(traceFlow()) {
  auto flow = message.header().flow;
  auto capturing = traceCapturing();
  if (!flow && (capturing || traceEnabled(TraceCategory::kRpc))) {
    flow = traceNewFlow();
  }

  // A program traced for its messages follows what it does to answer a call as it follows what it
  // starts.
  if (capturing) {
    flow |= kTraceFlowCaptured;
  }
  if (flow != message.header().flow) {
    message.setFlow(flow);
  }

  traceSetFlow(flow);
  traceFlowIn(TraceCategory::kRpc, name, flow, message.header().txid);
}

Server::~Server() {
  // The loop and every reference read this before touching the server. A call still being answered
  // owns its own message, and its reference now answers nothing.
  //
  // Cleared before the outbox and channel are destroyed as members afterwards. A loop suspended on
  // the channel is woken by that close, since closing a handle cancels its bindings with kCanceled,
  // and one waiting for the outbox to empty by the outbox's destruction; either finds this null
  // before touching anything. That wake is also what lets a loop on a server destroyed before
  // its far end closed finish rather than wait forever.
  shared_->server = nullptr;
}

void Server::start() {
  if (!running_) {
    running_ = true;
    executor_.spawn(serve(shared_));
  }
}

SystemCallError Server::reply(const MessageHeader &to, capnp::MessageBuilder &results,
                              const Handle *handles, size_t handleCount, const char *name,
                              MessageFlags flags) {
  if (to.txid == 0) {
    return SystemCallError::kInvalid;
  }

  MessageHeader header = {};
  header.magic = kMagic;
  header.txid = to.txid;
  header.interfaceId = interfaceId_;
  header.flow = to.flow;
  header.ordinal = to.ordinal;
  header.kind = MessageKind::kReply;
  header.flags = (flags | to.flags) & MessageFlags::kSecret;

  // Before the write, which can wake the caller, so the reply leaves before it arrives in the
  // trace.
  traceFlowOut(TraceCategory::kRpc, name ? name : "rpc reply", header.flow, header.txid);
  return outbox_.reply(header, results, handles, handleCount);
}

SystemCallError Server::fail(const MessageHeader &to, SystemCallError status, const char *name) {
  // No transaction to answer. One-way messages and events carry none, and failing to handle one is
  // the service's problem, not something the far end asked about.
  if (to.txid == 0) {
    return SystemCallError::kSuccess;
  }

  MessageHeader header = {};
  header.magic = kMagic;
  header.txid = to.txid;
  header.interfaceId = interfaceId_;
  header.flow = to.flow;
  header.ordinal = to.ordinal;
  header.kind = MessageKind::kReply;
  header.flags = MessageFlags::kError | (to.flags & MessageFlags::kSecret);
  header.status = static_cast<int32_t>(status);

  traceFlowOut(TraceCategory::kRpc, name ? name : "rpc reply", header.flow, header.txid);
  return outbox_.send(header, Outbox::Limit::kNone);
}

void Server::failed(void *state, const MessageHeader &header, SystemCallError status) {
  // An error reply that failed has nothing left to say, and a reply refused for its handles still
  // owes the caller an answer.
  if ((header.kind == MessageKind::kReply) && !has(header.flags, MessageFlags::kError)) {
    static_cast<Server *>(state)->fail(header, status);
  }
}

// `shared` is a parameter rather than read from the server here, since parameters are copied
// into the frame when it is created, and a spawned task first runs only when the executor reaches
// it: a server started and destroyed before then would otherwise be read after it was freed.
Task Server::serve(std::shared_ptr<Shared> shared) {
  if (shared->server == nullptr) {
    co_return;
  }

  // One binding for the loop's life, rather than one per wait, released with the frame as the
  // client's reader releases its own, and edge-triggered for the same reason. Edge matters more
  // here: while the loop waits for its outbox it leaves calls unread, and a level binding would
  // report them again after every packet, keeping the executor busy taking them.
  Watch readable(executor_, channel_.handle(), kAwaitSignals, kWaitEdge);

  // Kept across reads, so a read after a wait reuses the buffer. A handler takes it with it.
  Message message;

  // Whether the last read left nothing to read, so the next step is to wait rather than to find
  // that out with another read. Never true before the first read: the channel may have been written
  // to before the watch was bound, and an edge-triggered binding reports only what comes after.
  auto drained = false;

  while (running_) {
    // A caller that is not reading its replies is not read from either until it catches up, so its
    // backlog waits in its own calls rather than in this service. Destroying the server empties the
    // outbox, which resumes this to find it gone.
    if (!outbox_.empty()) {
      co_await outbox_.drained();
      if (shared->server == nullptr) {
        co_return;
      }

      continue;
    }

    auto status = std::exchange(drained, false) ? SystemCallError::kNotReady
                                                : message.receive(channel_.handle());

    if (status == SystemCallError::kNotReady) {
      auto woken = co_await readable;

      // Everything below touches the server, and this is one of the points where it can have been
      // destroyed while this frame was suspended. Destroying it closes the channel, which ends the
      // watch with kCanceled, so a destroyed server's loop reaches this check once its executor
      // next runs.
      if (shared->server == nullptr) {
        co_return;
      }

      // The watch has ended, by the channel being closed or transferred, or could not be made.
      // Nothing would wake this again.
      if (woken != SystemCallError::kSuccess) {
        break;
      }

      continue;
    }

    // The far end has gone, or the read failed in a way that waiting will not fix.
    if (status != SystemCallError::kSuccess) {
      break;
    }

    drained = message.drained();

    auto framing = message.validate(interfaceId_);
    if (framing != HeaderError::kValid) {
      // A message with a corrupt header has no transaction that can be trusted, so nothing is
      // answered. Its handles still belong to this process and must be closed.
      message.closeHandles();
      continue;
    }

    // Services send events rather than receive them, and a reply answers a call this server never
    // made. Either is a protocol error by the far end.
    auto kind = message.header().kind;
    if (kind != MessageKind::kCall && kind != MessageKind::kOneWay) {
      message.closeHandles();
      continue;
    }

    // The handler owns the message from here, including its handles. It runs until its first
    // suspension, and the loop resumes reading whether or not it has finished.
    handler_(*this, std::move(message), state_);
  }

  running_ = false;

  // Set after running_, since they mean different things: running_ says the loop was asked to stop,
  // this says it has. Nothing suspends between here and the frame destroying itself, so an observer
  // of this flag knows the loop will not touch the server again. Calls already handed out may; see
  // idle().
  finished_ = true;

  // Last, so nothing after it touches a member. This still runs inside the loop's frame, so it must
  // not destroy the server; it tells the owner there is a finished server to sweep.
  if (ended_ != nullptr) {
    ended_(endedState_);
  }
}
} // namespace desktop::base::rpc
