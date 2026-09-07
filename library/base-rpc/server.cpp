/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   RPC server
 *   Desktop Base Library
 **********************************************************/
#include <base/error.h>
#include <base/rpc/server.h>
#include <exception>
#include <utility>

namespace desktop::base::rpc {

void Handled::promise_type::unhandled_exception() noexcept {
  // A handler with nothing to answer on. Nothing is owed and there is nowhere to send it.
  if (target_.server == nullptr) {
    return;
  }

  // What the caller is owed rather than what went wrong. A handler that threw has said nothing
  // about the results, so there is nothing to send but a status.
  //
  // kInvalid unless the exception is one base::errorOf recognises, which is what a handler reaching
  // a failed system call through <base/object.h> raises: that failure is a better answer than "the
  // request was wrong", and a caller that asked for something the service could not allocate should
  // hear kNoMemory rather than be told it asked wrongly.
  //
  // Everything else keeps kInvalid, and the one that matters is kj::Exception -- a payload that
  // will not decode, which is not a std::exception and is exactly the case the default describes.
  auto status = SystemCallError::kInvalid;

  // Rethrown rather than taken from std::current_exception, which would allocate on a path that has
  // already failed once.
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
  header.txid = target_.txid;
  header.ordinal = target_.ordinal;

  target_.server->fail(header, status);
}

Server::~Server() {
  // What reads this is the loop, where it next wakes. There is nothing else to do here: the channel
  // is not this object's, and a call still being answered owns its own message.
  *alive_ = false;
}

void Server::start() {
  if (!running_) {
    running_ = true;
    executor_.spawn(serve());
  }
}

SystemCallError Server::reply(const MessageHeader &to, capnp::MessageBuilder &results,
                              const Handle *handles, size_t handleCount) {
  if (to.txid == 0) {
    return SystemCallError::kInvalid;
  }

  MessageHeader header = {};
  header.magic = kMagic;
  header.txid = to.txid;
  header.interfaceId = interfaceId_;
  header.ordinal = to.ordinal;
  header.kind = MessageKind::kReply;
  header.flags = MessageFlags::kNone;

  return send(channel_, header, results, handles, handleCount);
}

SystemCallError Server::fail(const MessageHeader &to, SystemCallError status) {
  // Nothing to answer on. A one-way message and an event both carry no transaction, and a failure
  // to handle one is the service's own problem rather than something the far end asked about.
  if (to.txid == 0) {
    return SystemCallError::kSuccess;
  }

  MessageHeader header = {};
  header.magic = kMagic;
  header.txid = to.txid;
  header.interfaceId = interfaceId_;
  header.ordinal = to.ordinal;
  header.kind = MessageKind::kReply;
  header.flags = MessageFlags::kError;
  header.status = static_cast<int32_t>(status);

  return send(channel_, header);
}

Task Server::serve() {
  // Copied into the frame before anything can suspend, because after a suspension there may be no
  // server left to read it from.
  auto alive = alive_;

  while (running_) {
    Message message;
    auto status = message.receive(channel_);

    if (status == SystemCallError::kNotReady) {
      // A channel is a counting source, so this binding repeats and the wait can be made again.
      co_await Awaitable(executor_, channel_);

      // Everything below this line touches the server, and this is the one place the server can
      // have gone while this frame was suspended.
      if (!*alive) {
        co_return;
      }

      continue;
    }

    // The far end has gone, or the read failed in a way waiting will not fix.
    if (status != SystemCallError::kSuccess) {
      break;
    }

    auto framing = message.validate(interfaceId_);
    if (framing != HeaderError::kValid) {
      // Nothing can be answered: a message whose header did not survive has no transaction worth
      // trusting to reply on. Its handles are still this process's to close.
      message.closeHandles();
      continue;
    }

    // An event is something a service sends rather than receives, and a reply is an answer to a
    // call this never made. Both are the far end speaking out of turn.
    auto kind = message.header().kind;
    if (kind != MessageKind::kCall && kind != MessageKind::kOneWay) {
      message.closeHandles();
      continue;
    }

    // The handler owns it from here, including the handles. It runs until its first wait on this
    // stack, and the loop goes back to reading whether it finished or not.
    handler_(*this, std::move(message), state_);
  }

  running_ = false;

  // After running_ rather than instead of it, because the two say different things: that one says
  // the loop was asked to stop, and this one says it has. Nothing suspends between here and the
  // frame destroying itself, so whoever sees this has a server nothing can reach.
  finished_ = true;

  // And last of all, so that nothing below it can touch a member. This still runs inside the
  // loop's own frame, so what it must not do is destroy this server; what it is for is telling
  // whoever owns one that there is now something to sweep.
  if (ended_ != nullptr) {
    ended_(endedState_);
  }
}
} // namespace desktop::base::rpc
