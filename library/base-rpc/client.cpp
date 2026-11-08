/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   RPC client
 *   Desktop Base Library
 **********************************************************/
#include <base/rpc/client.h>
#include <base/trace.h>
#include <exception>
#include <utility>

namespace desktop::base::rpc {
namespace {

// The flow a message sent now carries: the thread's, or, from a thread with none, a new one when
// round trips are traced, so the call can still be followed through the services it reaches. A
// program traced for its messages marks it, so those services record it too.
uint64_t sendingFlow() {
  auto flow = traceFlow();
  auto capturing = traceCapturing();
  if (!flow && (capturing || traceEnabled(TraceCategory::kRpc))) {
    flow = traceNewFlow();
  }
  if (capturing) {
    flow |= kTraceFlowCaptured;
  }
  return flow;
}

} // namespace

Client::~Client() {
  stop();

  // After stop(), so anything it woke was woken while the client still existed. The reader checks
  // this when it next wakes.
  //
  // Before the channel closes as a member afterwards: closing cancels the reader's binding with
  // kCanceled, which wakes a reader suspended on the channel to find this false, as for Server.
  *alive_ = false;
}

uint32_t Client::nextTxid() {
  // Zero marks a message with no transaction, so calls never use it. Wrapping is fine: a
  // transaction ID only has to be unique among the few outstanding calls. Atomic for a blocking
  // client, whose calls come from any thread.
  uint32_t txid;
  do {
    txid = __atomic_add_fetch(&txid_, 1, __ATOMIC_RELAXED);
  } while (txid == 0);

  return txid;
}

Client::Pending *Client::find(uint32_t txid) {
  for (auto &pending : pending_) {
    if (pending->txid == txid) {
      return pending.get();
    }
  }

  return nullptr;
}

void Client::release(Pending *pending) {
  // The round trip's span ends here, since every call passes through: await_resume releases, and a
  // stopped client resumes its waiters with an error so they reach this point too. A pending call
  // that was never awaited is the exception; the report shows a span that never ended rather than
  // inventing a duration.
  traceAsyncEnd(TraceCategory::kRpc, pending->traceName, pending->traceSpan);
  pending->traceSpan = 0;

  for (size_t i = 0; i < pending_.size(); ++i) {
    if (pending_[i].get() == pending) {
      auto finished = std::move(pending_[i]);
      pending_[i] = std::move(pending_.back());
      pending_.pop_back();

      // Kept for the next call, as many as were ever in flight at once. Emptied first, so a reply
      // nobody took closes its handles now rather than when the record is reused.
      *finished = Pending();
      spare_.push_back(std::move(finished));
      return;
    }
  }
}

void Client::start() {
  if (executor_ && !running_) {
    running_ = true;
    executor_->spawn(reader(alive_));
  }
}

void Client::stop() {
  if (!executor_) {
    return;
  }

  running_ = false;

  // Every remaining waiter expects a reply that will not come. Resuming each with an error lets
  // those coroutines finish rather than leak their frames.
  for (auto &pending : pending_) {
    if (!pending->done) {
      pending->done = true;
      pending->status = SystemCallError::kCanceled;

      if (pending->waiter) {
        executor_->ready(std::exchange(pending->waiter, {}));
      }
    }
  }
}

Client::Result Client::Awaiter::await_resume() {
  if (!pending_) {
    return Result(std::move(reply_), status_);
  }

  Result result(std::move(pending_->reply), pending_->status);
  client_.release(pending_);
  return result;
}

Client::Result Client::Awaiter::wait() {
  // A call on an executor completes only when its reader runs, which waiting here would prevent.
  if (pending_) {
    std::terminate();
  }

  return await_resume();
}

Client::Awaiter Client::callBlocking(uint16_t ordinal, capnp::MessageBuilder &request,
                                     const Handle *handles, size_t handleCount, const char *name,
                                     MessageFlags flags) {
  MessageHeader header = {};
  header.txid = nextTxid();
  header.magic = kMagic;
  header.interfaceId = interfaceId_;
  header.flow = sendingFlow();
  header.ordinal = ordinal;
  header.kind = MessageKind::kCall;
  header.flags = flags;

  // A span on this thread, since the call is made and answered here.
  auto *traced = name ? name : "rpc call";
  auto span = traceAsyncSend(TraceCategory::kRpc, traced, header.flow, header.txid);

  Message reply;
  auto sent = false;
  auto status = rpc::call(channel_.handle(), header, request, handles, handleCount, reply, sent);
  traceAsyncEnd(TraceCategory::kRpc, traced, span);

  if (status == SystemCallError::kSuccess) {
    // A reply that is not one for this interface is refused, as the reader drops it, but reported:
    // a blocking caller has nothing else to wait for.
    if ((reply.validate(interfaceId_) != HeaderError::kValid) ||
        (reply.header().kind != MessageKind::kReply) || (reply.header().txid != header.txid)) {
      reply.closeHandles();
      status = SystemCallError::kUnexpected;
    } else if (has(reply.header().flags, MessageFlags::kError)) {
      status = static_cast<SystemCallError>(reply.header().status);
      reply.closeHandles();
    }
  } else if (status == SystemCallError::kPeerClosed) {
    __atomic_store_n(&finished_, true, __ATOMIC_RELEASE);
  }

  return Awaiter(*this, std::move(reply), status, sent);
}

Client::Awaiter Client::call(uint16_t ordinal, capnp::MessageBuilder &request,
                             const Handle *handles, size_t handleCount, const char *name,
                             MessageFlags flags) {
  if (!executor_) {
    return callBlocking(ordinal, request, handles, handleCount, name, flags);
  }

  if (spare_.empty()) {
    pending_.push_back(std::make_unique<Pending>());
  } else {
    pending_.push_back(std::move(spare_.back()));
    spare_.pop_back();
  }

  auto *pending = pending_.back().get();
  pending->txid = nextTxid();

  MessageHeader header = {};
  header.magic = kMagic;
  header.txid = pending->txid;
  header.interfaceId = interfaceId_;
  header.flow = sendingFlow();
  header.ordinal = ordinal;
  header.kind = MessageKind::kCall;
  header.flags = flags;

  // Opened before the write, so the span covers encoding and the channel write as well as the wait.
  pending->traceName = name ? name : "rpc call";
  pending->traceSpan =
      traceAsyncSend(TraceCategory::kRpc, pending->traceName, header.flow, header.txid);

  SystemCallError status;
  try {
    status = outbox_->send(header, request, handles, handleCount, Outbox::Limit::kNone);
  } catch (...) {
    release(pending);
    throw;
  }

  if (status != SystemCallError::kSuccess) {
    // A call that was never written will not be answered, so it is complete before it is awaited
    // and await_ready says so.
    pending->status = status;
    pending->done = true;
  }

  return Awaiter(*this, pending, status == SystemCallError::kSuccess);
}

SystemCallError Client::notify(uint16_t ordinal, capnp::MessageBuilder &request,
                               const Handle *handles, size_t handleCount, const char *name,
                               MessageFlags flags) {
  MessageHeader header = {};
  header.magic = kMagic;
  header.txid = 0;
  header.interfaceId = interfaceId_;
  header.flow = sendingFlow();
  header.ordinal = ordinal;
  header.kind = MessageKind::kOneWay;
  header.flags = flags;

  // No span, since nothing comes back; the flow record alone marks it leaving.
  traceFlowOut(TraceCategory::kRpc, name ? name : "rpc message", header.flow);

  // A blocking client has no outbox, so a full channel refuses with kNotReady, as one past the
  // outbox's bound does.
  if (!outbox_) {
    return rpc::send(channel_.handle(), header, request, handles, handleCount);
  }

  return outbox_->send(header, request, handles, handleCount, Outbox::Limit::kBounded);
}

void Client::failed(void *state, const MessageHeader &header, SystemCallError status) {
  auto &client = *static_cast<Client *>(state);
  auto *pending = header.txid ? client.find(header.txid) : nullptr;
  if (!pending || pending->done) {
    return;
  }

  pending->status = status;
  pending->done = true;
  if (pending->waiter) {
    client.executor_->ready(std::exchange(pending->waiter, {}));
  }
}

// `alive` is a parameter rather than read from the client here, since parameters are copied
// into the frame when it is created, and a spawned task first runs only when the executor reaches
// it: a client started and destroyed before then would otherwise be read after it was freed.
Task Client::reader(std::shared_ptr<bool> alive) {
  if (!*alive) {
    co_return;
  }

  // One binding for the reader's life, rather than one per wait. Released when the frame is, which
  // the checks of `alive` below allow for: a closed channel's binding has already ended.
  //
  // Edge-triggered, since the reader reads until the channel is empty before waiting: the next
  // message then raises kSignalReady again. A level binding would also report again as each packet
  // was delivered, costing a wait and an empty read per message.
  Watch readable(*executor_, channel_.handle(), kAwaitSignals, kWaitEdge);

  // Kept across reads, so a read after a wait reuses the buffer. A reply takes it with it.
  Message message;

  // Whether the last read left nothing to read, as in Server::serve.
  auto drained = false;

  while (running_) {
    auto status = std::exchange(drained, false) ? SystemCallError::kNotReady
                                                : message.receive(channel_.handle());

    if (status == SystemCallError::kNotReady) {
      auto woken = co_await readable;

      // Everything below touches the client, and this is the only point where it can have been
      // destroyed while this frame was suspended. Destroying it closes the channel, which ends the
      // watch with kCanceled, so a destroyed client's reader reaches this check once its executor
      // next runs.
      if (!*alive) {
        co_return;
      }

      // The watch has ended, by the channel being closed or transferred, or could not be made.
      // Nothing would wake this again.
      if (woken != SystemCallError::kSuccess) {
        break;
      }

      continue;
    }

    if (status != SystemCallError::kSuccess) {
      break;
    }

    drained = message.drained();

    // A message that is not a reply for this interface is dropped, along with its handles, since
    // nothing else will close them.
    if (message.validate(interfaceId_) != HeaderError::kValid) {
      message.closeHandles();
      continue;
    }

    if (message.header().kind != MessageKind::kReply) {
      message.closeHandles();
      continue;
    }

    auto *pending = find(message.header().txid);
    if (pending == nullptr) {
      // No one is waiting for this transaction: a reply to an abandoned call, or a transaction the
      // far end made up.
      message.closeHandles();
      continue;
    }

    if (has(message.header().flags, MessageFlags::kError)) {
      pending->status = static_cast<SystemCallError>(message.header().status);
      message.closeHandles();
    } else {
      pending->reply = std::move(message);
    }

    pending->done = true;

    if (pending->waiter) {
      executor_->ready(std::exchange(pending->waiter, {}));
    }
  }

  stop();

  // Set after stop(), since they mean different things: stop() means no one is waiting for a reply,
  // this means the reader itself is gone. Nothing suspends between here and the frame destroying
  // itself, so an observer of this flag holds a client nothing can reach.
  finished_ = true;
}
} // namespace desktop::base::rpc
