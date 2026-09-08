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

// Error-reply destination captured by a handler coroutine's promise. The promise finds it
// among the handler arguments, including the implicit service argument. Unhandled decode
// or handler exceptions become error replies instead of terminating a detached Task.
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

// Serves one caller's channel. Handlers own their messages, so requests can overlap while
// sharing a service object and its single-threaded executor. New connections arrive through
// Provider::connect; the channel identifies the connection without peer credentials.
//
// The detached receive loop can outlive stop(). Keep the server and its dependencies alive
// until the loop finishes or its executor is torn down; finished() reports loop completion.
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
