/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   RPC server
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/executor.h>
#include <base/rpc/message.h>
#include <concepts>
#include <coroutine>
#include <desktop/export.h>

namespace desktop::base::rpc {

class Server;

// A handler's coroutine.
//
// Distinct from Task for one reason: an exception escaping a Task calls std::terminate, and
// decoding a message from another process is exactly where one comes from. Cap'n Proto checks every
// pointer as it follows it and throws when one is out of bounds, so a payload a client made up is a
// throw inside a handler -- and a service that a client can stop by writing nonsense at it is not a
// service.
//
// What escapes here becomes an error reply instead. The promise is constructed from the same
// arguments the handler was called with, which is where it gets the server and the transaction to
// answer on.
// Where an error reply goes when a handler does not get as far as sending one.
//
// A handler is a member coroutine of a service, so its promise is constructed with the service as
// well as the context -- the implicit object argument comes first, as it does for any member
// function. Rather than knowing what a service or a context is, the promise asks each argument for
// one of these and takes the first that has one.
struct ReplyTarget {
  Server *server = nullptr;
  uint32_t txid = 0;
  uint16_t ordinal = 0;
};

// Anything a handler can be called with that knows where a reply goes.
template <typename T>
concept Answerable = requires(const T &value) {
  { value.replyTarget() } -> std::same_as<ReplyTarget>;
};

struct Handled {
  struct promise_type {
    // The names below are the language's rather than a style choice.
    //
    // Variadic because the arguments differ by how the handler was written. A generated service
    // method is called with the service and a context; the raw form takes a server and a message.
    // What matters is which of them can say where a reply goes.
    template <typename... Args> explicit promise_type(Args &...args) { bind(args...); }

    Handled get_return_object() const noexcept { return {}; }

    // Not suspended before its first line, unlike Task. A handler that answers without waiting for
    // anything should do so on the loop's stack rather than costing a trip through the ready queue,
    // and one that does wait suspends at its first co_await like any other.
    std::suspend_never initial_suspend() const noexcept { return {}; }

    std::suspend_never final_suspend() const noexcept { return {}; }
    void return_void() const noexcept {}

    void unhandled_exception() noexcept;

  private:
    // Nothing left to ask. A handler taking nothing that can name a reply target is one whose
    // exceptions go nowhere, which is the raw form's problem to avoid rather than this one's.
    void bind() {}

    template <typename First, typename... Rest> void bind(First &first, Rest &...rest) {
      if constexpr (Answerable<First>) {
        target_ = first.replyTarget();
      } else {
        bind(rest...);
      }
    }

    ReplyTarget target_;
  };
};

// The service's end of a channel: reads messages, checks them, and hands each to a handler.
//
// The handler owns the message it is given, so the loop is free to read the next one while an
// earlier handler is still waiting on something. That is the whole reason a handler is a coroutine
// rather than a function returning a reply.
//
// This has to outlive every Executor::run that could resume its loop. The loop is a detached
// coroutine holding a reference to this, and stop() is read where the loop next wakes rather than
// where it is called -- so destroying one while its executor still has the binding leaves a
// coroutine that will resume into freed memory. An executor per service, torn down together, is
// the arrangement that cannot get this wrong.
class Export Server {
public:
  // Called once per message that survived the framing checks. It takes the message by value
  // because it owns it from then on, including the handles it arrived with.
  //
  // `state` is whatever was given at construction and is passed straight back. A generated
  // dispatcher is a plain function and has nowhere else to find the service it routes to.
  using Handler = Handled (*)(Server &server, Message message, void *state);

  Server(Executor &executor, ChannelHandle channel, uint64_t interfaceId, Handler handler,
         void *state = nullptr)
      : executor_(executor), channel_(channel), interfaceId_(interfaceId), handler_(handler),
        state_(state) {}

  Server(const Server &) = delete;
  Server &operator=(const Server &) = delete;

  void start();
  void stop() { running_ = false; }

  // Whether the loop has ended, which is the one thing that makes destroying this safe.
  //
  // Having asked it to stop is not enough: stop() is read where the loop next wakes, and until it
  // has woken there is still a frame that will resume into whatever this was. This is set by the
  // loop itself as the last thing it does, and nothing suspends between that and the frame going --
  // so a caller on the executor's thread that sees it true is looking at a server nothing can
  // reach any more.
  //
  // What ends a loop without being asked to is the far end closing, which is what a process exiting
  // does to the channel it was created holding. That is how a loader learns a session is over.
  bool finished() const { return finished_; }

  ChannelHandle channel() const { return channel_; }
  uint64_t interfaceId() const { return interfaceId_; }

  // Answers a call with results.
  SystemCallError reply(const MessageHeader &to, capnp::MessageBuilder &results,
                        const Handle *handles = nullptr, size_t handleCount = 0);

  // Answers a call with a failure the interface has no way to describe -- an ordinal nobody
  // implements, a payload that would not decode. A one-way message or an event is not answered at
  // all, having no transaction to answer on, and asking to is quietly nothing.
  SystemCallError fail(const MessageHeader &to, SystemCallError status);

private:
  Task serve();

  Executor &executor_;
  ChannelHandle channel_;
  uint64_t interfaceId_;
  Handler handler_;
  void *state_;
  bool running_ = false;
  bool finished_ = false;
};
} // namespace desktop::base::rpc
