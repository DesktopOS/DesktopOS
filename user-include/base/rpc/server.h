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
#include <memory>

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

// Export because unhandled_exception below is the one member with a definition elsewhere, and every
// handler in every program is a coroutine whose frame calls it.
struct Export Handled {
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
// One of these per caller, and that is not the same as a server per caller. What is shared by all
// of them is everything that would be expensive: one thread, one Executor, one port, and one
// service object, which every connection's handler is called on. What a caller adds is this --
// forty-odd bytes -- a coroutine frame, and one binding in the kernel. That is an event loop with
// per-connection state, which is what a server serving many clients has always been; the name here
// says listener and means connection, which is the one misleading thing about it.
//
// It could not be otherwise. Serving several callers over one channel needs each message to say who
// sent it, and there is nowhere truthful to say that: MessageHeader has no such field, and the
// kernel supplies none -- channelRead hands back bytes and handles and says nothing about the
// writer. An identifier in the envelope would be one the caller wrote, so any caller could claim to
// be any other. What is attested is which channel a message arrived on, so the channel is the
// identity, and one per caller is what having identities at all consists of. Servers elsewhere that
// do multiplex a socket rely on SO_PEERCRED or its equivalent, which is exactly the thing this
// system does not have.
//
// New connections arrive through Provider::connect in services/loader/service_registry.capnp -- the
// accept() of this system. A service is told about a caller and given that caller's channel; it
// builds one of these on it and goes back to waiting.
//
// This should outlive every Executor::run that could resume its loop. The loop is a detached
// coroutine holding a reference to this, and stop() is read where the loop next wakes rather than
// where it is called -- so a server destroyed while its executor still has the binding is one the
// loop would resume into. It ends the loop instead, see alive_ below, but that is a frame that has
// not run and a message that will not be answered. An executor per service, torn down together, is
// the arrangement that cannot get this wrong; finished() below is what a service holding many of
// these asks instead, since it cannot tear its executor down for each one.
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

  ~Server();

  Server(const Server &) = delete;
  Server &operator=(const Server &) = delete;

  void start();
  void stop() { running_ = false; }

  // Called once, on the executor's thread, as the loop ends -- which is the far end closing, or a
  // stop() being read. A service holding many of these otherwise has to notice by asking, and one
  // whose work is driven by its callers has nothing to ask from: the compositor's screen is
  // repainted when a window commits or the pointer moves, and a client that has exited does
  // neither. Set before start(); a server nobody set one on is a server nobody has to be told
  // about.
  //
  // It runs inside the loop's own frame, so it must not destroy this server. Queueing the sweep is
  // what it is for; doing the sweep is for wherever that queue is drained.
  using Ended = void (*)(void *);
  void onEnded(Ended ended, void *state) {
    ended_ = ended;
    endedState_ = state;
  }

  // Whether the loop has ended.
  //
  // Having asked it to stop is not enough: stop() is read where the loop next wakes, and until it
  // has woken there is still a frame with a message left in it. This is set by the loop itself as
  // the last thing it does, and nothing suspends between that and the frame going -- so a caller on
  // the executor's thread that sees it true is looking at a server nothing can reach any more.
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
  Ended ended_ = nullptr;
  void *endedState_ = nullptr;
  bool running_ = false;
  bool finished_ = false;

  // Whether this still exists, as the loop can ask it. Client's alive_ says why, of the other
  // direction and for the same reason.
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};
} // namespace desktop::base::rpc
