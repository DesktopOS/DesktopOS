/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   RPC client
 *   Desktop Base Library
 **********************************************************/
#include <base/rpc/client.h>
#include <base/trace.h>
#include <utility>

namespace desktop::base::rpc {

Client::~Client() {
  stop();

  // Last, so that anything stop() woke was woken by a client that still existed. What reads this is
  // the reader, where it next wakes.
  *alive_ = false;
}

uint32_t Client::nextTxid() {
  // Zero is what a message with no transaction carries, so a call never has it. Wrapping is fine:
  // a transaction only has to be unique among what is outstanding, which is a handful.
  do {
    ++txid_;
  } while (txid_ == 0);

  return txid_;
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
  // Where the round trip's span closes, because this is the one place every call passes through:
  // await_resume releases, and a client that stopped resumes its waiters with an error so that they
  // reach that same point. A pending nobody ever awaited is the exception, and the report says a
  // span never ended rather than inventing a time for it.
  traceAsyncEnd(TraceCategory::kRpc, pending->traceName, pending->traceSpan);
  pending->traceSpan = 0;

  for (size_t i = 0; i < pending_.size(); ++i) {
    if (pending_[i].get() == pending) {
      pending_[i] = std::move(pending_.back());
      pending_.pop_back();
      return;
    }
  }
}

void Client::start() {
  if (!running_) {
    running_ = true;
    executor_.spawn(reader());
  }
}

void Client::stop() {
  running_ = false;

  // Everything still waiting is waiting for a reply that is not coming. Resuming each with an
  // error is what lets those coroutines finish rather than leak their frames.
  for (auto &pending : pending_) {
    if (!pending->done) {
      pending->done = true;
      pending->status = SystemCallError::kCanceled;

      if (pending->waiter) {
        executor_.ready(std::exchange(pending->waiter, {}));
      }
    }
  }
}

Client::Result Client::Awaiter::await_resume() {
  Result result(std::move(pending_->reply), pending_->status);
  client_.release(pending_);
  return result;
}

Client::Awaiter Client::call(uint16_t ordinal, capnp::MessageBuilder &request,
                             const Handle *handles, size_t handleCount, const char *name) {
  pending_.push_back(std::make_unique<Pending>());
  auto *pending = pending_.back().get();
  pending->txid = nextTxid();

  // Opened before the write, so the span covers encoding and the channel write as well as the
  // wait. What a caller wants to know about a round trip is what the whole of it cost.
  pending->traceName = name ? name : "rpc call";
  pending->traceSpan = traceAsyncBegin(TraceCategory::kRpc, pending->traceName);

  MessageHeader header = {};
  header.magic = kMagic;
  header.txid = pending->txid;
  header.interfaceId = interfaceId_;
  header.ordinal = ordinal;
  header.kind = MessageKind::kCall;
  header.flags = MessageFlags::kNone;

  if (auto status = send(channel_, header, request, handles, handleCount);
      status != SystemCallError::kSuccess) {
    // Nothing is going to answer a call that was never written, so this is finished before it is
    // awaited and await_ready says so.
    pending->status = status;
    pending->done = true;
  }

  return Awaiter(*this, pending);
}

SystemCallError Client::notify(uint16_t ordinal, capnp::MessageBuilder &request,
                               const Handle *handles, size_t handleCount) {
  MessageHeader header = {};
  header.magic = kMagic;
  header.txid = 0;
  header.interfaceId = interfaceId_;
  header.ordinal = ordinal;
  header.kind = MessageKind::kOneWay;
  header.flags = MessageFlags::kNone;

  return send(channel_, header, request, handles, handleCount);
}

Task Client::reader() {
  // Copied into the frame before anything can suspend, because after a suspension there may be no
  // client left to read it from.
  auto alive = alive_;

  while (running_) {
    Message message;
    auto status = message.receive(channel_);

    if (status == SystemCallError::kNotReady) {
      // A channel is a counting source, so this binding repeats and the wait can be made again.
      co_await Awaitable(executor_, channel_);

      // Everything below this line touches the client, and this is the one place the client can
      // have gone while this frame was suspended.
      if (!*alive) {
        co_return;
      }

      continue;
    }

    if (status != SystemCallError::kSuccess) {
      break;
    }

    // A reply that is not for this interface, or is not a reply at all, is dropped rather than
    // matched. Its handles go with it: nothing else is going to close them.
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
      // Nobody is waiting for this transaction: a reply to a call that was abandoned, or a
      // transaction the far end made up.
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
      executor_.ready(std::exchange(pending->waiter, {}));
    }
  }

  stop();

  // After stop() rather than instead of it, because the two say different things: that one says
  // nothing is left waiting for a reply, and this one says the reader itself is gone. Nothing
  // suspends between here and the frame destroying itself, so whoever sees this has a client
  // nothing can reach.
  finished_ = true;
}
} // namespace desktop::base::rpc
