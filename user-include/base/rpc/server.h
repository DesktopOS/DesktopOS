/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   RPC server
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/channel.h>
#include <base/executor.h>
#include <base/rpc/message.h>
#include <concepts>
#include <coroutine>
#include <desktop/export.h>
#include <memory>
#include <utility>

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

// Handler arguments that know where a reply goes.
template <typename T>
concept Answerable = requires(const T &value) {
  { value.replyTarget() } -> std::same_as<ReplyTarget>;
};

// Export because unhandled_exception below is defined out of line, and every handler coroutine's
// frame calls it.
struct Export Handled {
  struct promise_type {
    // These names are required by the language.
    //
    // Variadic because handlers take different arguments: a generated service method takes the
    // service and a context, the raw form a server and a message. What matters is which can name a
    // reply target.
    template <typename... Args> explicit promise_type(Args &...args) { bind(args...); }

    Handled get_return_object() const noexcept { return {}; }

    // Not initially suspended, unlike Task: a handler that answers immediately should do so on the
    // loop's stack without a trip through the ready queue, and one that waits suspends at its first
    // co_await.
    std::suspend_never initial_suspend() const noexcept { return {}; }

    std::suspend_never final_suspend() const noexcept { return {}; }
    void return_void() const noexcept {}

    void unhandled_exception() noexcept;

  private:
    // Base case. A handler whose arguments name no reply target has nowhere to send exceptions;
    // avoiding that is up to the raw form's callers.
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
// The server owns its channel and closes it when destroyed, which tells the far end the
// connection is over. A service reaping finished servers therefore releases each connection's
// handle with its server.
//
// The detached receive loop can outlive stop(). Keep the server and its dependencies alive
// until the loop finishes or its executor is torn down; finished() reports loop completion.
class Export Server {
public:
  // Called once per message that passed the framing checks. Takes the message by value since it
  // owns it from then on, including its handles.
  //
  // `state` is the value given at construction, passed back unchanged, since a generated dispatcher
  // is a plain function with nowhere else to find its service.
  using Handler = Handled (*)(Server &server, Message message, void *state);

  Server(Executor &executor, Channel channel, uint64_t interfaceId, Handler handler,
         void *state = nullptr)
      : executor_(executor), channel_(std::move(channel)), interfaceId_(interfaceId),
        handler_(handler), state_(state) {}

  ~Server();

  Server(const Server &) = delete;
  Server &operator=(const Server &) = delete;

  void start();
  void stop() { running_ = false; }

  // Stops and closes the channel now rather than when this is destroyed, for an owner that wants
  // the far end to see the connection end while it waits for finished(). Closing wakes a loop
  // waiting on the channel, so unlike stop() alone this needs nothing to arrive. Replies sent
  // afterwards fail.
  void close() {
    running_ = false;
    channel_.reset();
  }

  // Called once, on the executor's thread, when the loop ends: the far end closed, or stop() was
  // noticed. Without it a service holding many servers would have to poll, and one driven entirely
  // by its callers has no occasion to (the compositor repaints only when a window commits or the
  // pointer moves, and an exited client does neither). Set before start(); optional.
  //
  // Runs inside the loop's frame, so it must not destroy this server; it should queue cleanup to
  // run elsewhere.
  using Ended = void (*)(void *);
  void onEnded(Ended ended, void *state) {
    ended_ = ended;
    endedState_ = state;
  }

  // Whether the loop has ended.
  //
  // Calling stop() is not enough: it is noticed when the loop next wakes, and until then a frame
  // still holds a message. The loop sets this as its last action with nothing suspending
  // afterwards, so a caller on the executor thread seeing true knows nothing can reach this server
  // anymore.
  //
  // The loop also ends when the far end closes, as when a process exits; this is how the loader
  // learns a session is over.
  bool finished() const { return finished_; }

  // The channel, still owned here.
  ChannelHandle channel() const { return channel_.handle(); }
  uint64_t interfaceId() const { return interfaceId_; }

  // Replies to a call with results.
  SystemCallError reply(const MessageHeader &to, capnp::MessageBuilder &results,
                        const Handle *handles = nullptr, size_t handleCount = 0);

  // Replies to a call with a failure the interface cannot describe (an unimplemented ordinal, an
  // undecodable payload). One-way messages and events have no transaction, so this does nothing for
  // them.
  SystemCallError fail(const MessageHeader &to, SystemCallError status);

private:
  Task serve(std::shared_ptr<bool> alive);

  Executor &executor_;
  Channel channel_;
  uint64_t interfaceId_;
  Handler handler_;
  void *state_;
  Ended ended_ = nullptr;
  void *endedState_ = nullptr;
  bool running_ = false;
  bool finished_ = false;

  // Whether this object still exists, for the loop to check; see Client's alive_.
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};
} // namespace desktop::base::rpc
