/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   RPC server
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/channel.h>
#include <base/executor.h>
#include <base/rpc/message.h>
#include <base/trace.h>
#include <concepts>
#include <coroutine>
#include <desktop/export.h>
#include <memory>
#include <utility>

namespace desktop::base::rpc {

class Server;
struct Handled;

// Error-reply destination captured by a handler coroutine's promise. The promise finds it
// among the handler arguments, including the implicit service argument. Unhandled decode
// or handler exceptions become error replies instead of terminating a detached Task.
//
// `server` is null once the server has been destroyed. Services also compare it with their own
// servers, to tell callers apart.
struct ReplyTarget {
  Server *server = nullptr;
  uint32_t txid = 0;
  uint16_t ordinal = 0;

  // The call's flow, which an error reply carries back.
  uint64_t flow = 0;
};

// Serves one caller's channel. Handlers own their messages, so requests can overlap while
// sharing a service object and its single-threaded executor. New connections arrive through
// Provider::connect; the channel identifies the connection without peer credentials.
//
// The server owns its channel and closes it when destroyed, which tells the far end the
// connection is over.
//
// The detached receive loop can outlive stop(), and a call can outlive the loop: a handler
// suspended on other work, or a context it stored to answer later, still refers to the server. An
// owner reaping servers destroys one once finished() and idle() both hold, which releases the
// connection's handle with it. A server destroyed earlier is not touched afterwards, but its
// remaining calls can no longer be answered, and whatever else they use (the service object, the
// executor) must still exist.
class Export Server {
public:
  // Called once per message that passed the framing checks. Takes the message by value since it
  // owns it from then on, including its handles.
  //
  // `state` is the value given at construction, passed back unchanged, since a generated dispatcher
  // is a plain function with nowhere else to find its service.
  //
  // A handler that may answer after its first suspension holds a ServerReference, as generated
  // contexts do, so idle() knows about it.
  using Handler = Handled (*)(Server &server, Message message, void *state);

  Server(Executor &executor, Channel channel, uint64_t interfaceId, Handler handler,
         void *state = nullptr)
      : executor_(executor), channel_(std::move(channel)), outbox_(executor, channel_.handle()),
        interfaceId_(interfaceId), handler_(handler), state_(state) {
    outbox_.onFailure(&Server::failed, this);
  }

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
    outbox_.abandon();
    channel_.reset();
  }

  // Called once, on the executor's thread, when the loop ends: the far end closed, or stop() was
  // noticed. Without it a service holding many servers would have to poll, and one driven entirely
  // by its callers has no occasion to (the compositor repaints only when a window commits or the
  // pointer moves, and an exited client does neither). Set before start(); optional.
  //
  // Calls can still be in flight, and often this is what ends them: a service wakes the handlers
  // waiting for something on the caller's behalf. Nothing is called when the last of them
  // finishes, so an owner reaps at its next occasion, such as the next connection.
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
  // afterwards, so a caller on the executor thread seeing true knows no new call will arrive. Calls
  // already dispatched may still be running; see idle().
  //
  // The loop also ends when the far end closes, as when a process exits; this is how the loader
  // learns a session is over.
  bool finished() const { return finished_; }

  // Whether no call that arrived here is still being answered: every ServerReference to this
  // server, which a generated context and its handler's frame each hold, is gone. With finished(),
  // this is what makes destroying the server safe for its calls.
  //
  // One-way calls do not count, since they have nothing to answer and hold no reference. A service
  // whose one-way handlers suspend using per-caller state tracks those itself.
  //
  // A context a service keeps to answer later counts for as long as it is kept, so an owner drops
  // the ones a finished caller left before waiting for this, or it never holds. A server whose
  // handlers never suspend, and whose kept contexts belong to an object destroyed with it, can be
  // destroyed once finished() alone holds.
  bool idle() const { return shared_->calls == 0; }

  // The channel, still owned here.
  ChannelHandle channel() const { return channel_.handle(); }
  uint64_t interfaceId() const { return interfaceId_; }

  // Replies to a call with results, usually in the executor's next wait (see
  // library/executor.md#replying-and-waiting), which counts as written. So does a reply the
  // caller's full channel cannot take yet, which is kept; see Outbox in <base/rpc/message.h>. While
  // anything is kept the loop reads no more calls, so a caller that does not read its replies
  // stalls its own calls rather than growing the service's memory.
  //
  // The reply carries the call's flow, and `name`, the method's "Interface.method", names its
  // leaving in a trace ("rpc reply" for null). `flags` is kSecret for a $secret method, whose
  // payloads a trace leaves out; a reply to a call marked kSecret is marked too.
  SystemCallError reply(const MessageHeader &to, capnp::MessageBuilder &results,
                        const Handle *handles = nullptr, size_t handleCount = 0,
                        const char *name = nullptr, MessageFlags flags = MessageFlags::kNone);

  // Replies to a call with a failure the interface cannot describe (an unimplemented ordinal, an
  // undecodable payload). One-way messages and events have no transaction, so this does nothing for
  // them. `name` is as for reply().
  SystemCallError fail(const MessageHeader &to, SystemCallError status, const char *name = nullptr);

private:
  friend class ServerReference;

  // What outlives the server: whether it still exists, for the loop and for references to check,
  // and how many references there are. Belongs to the executor's thread, so neither is atomic.
  struct Shared {
    Server *server = nullptr;
    size_t calls = 0;
  };

  Task serve(std::shared_ptr<Shared> shared);

  // The outbox's report of a kept reply that will never be written, which answers the call with
  // the reason instead.
  static void failed(void *server, const MessageHeader &header, SystemCallError status);

  Executor &executor_;
  Channel channel_;

  // After the channel, so it is destroyed first: it must not write to a closed handle.
  Outbox outbox_;

  uint64_t interfaceId_;
  Handler handler_;
  void *state_;
  Ended ended_ = nullptr;
  void *endedState_ = nullptr;
  bool running_ = false;
  bool finished_ = false;

  // Shared because the answer must outlive the server; see Client's alive_. The destructor clears
  // `server`.
  std::shared_ptr<Shared> shared_ = std::make_shared<Shared>(Shared{this, 0});
};

// A call's hold on the server it arrived on. While one exists the server is not idle(), and once
// the server is destroyed it answers nothing rather than reaching freed memory. Use on the
// executor's thread.
class ServerReference {
public:
  ServerReference() = default;
  explicit ServerReference(Server &server) : shared_(server.shared_) { ++shared_->calls; }

  ServerReference(ServerReference &&other) noexcept : shared_(std::move(other.shared_)) {}
  ServerReference &operator=(ServerReference &&other) noexcept {
    if (this != &other) {
      reset();
      shared_ = std::move(other.shared_);
    }
    return *this;
  }

  ServerReference(const ServerReference &) = delete;
  ServerReference &operator=(const ServerReference &) = delete;

  ~ServerReference() { reset(); }

  // The server, or null once it has been destroyed or for an empty reference.
  Server *get() const { return shared_ ? shared_->server : nullptr; }

  // As Server's, failing with kBadFile once the server is gone, as a reply after close() does.
  SystemCallError reply(const MessageHeader &to, capnp::MessageBuilder &results,
                        const Handle *handles = nullptr, size_t handleCount = 0,
                        const char *name = nullptr,
                        MessageFlags flags = MessageFlags::kNone) const {
    auto *server = get();
    return server ? server->reply(to, results, handles, handleCount, name, flags)
                  : SystemCallError::kBadFile;
  }

  SystemCallError fail(const MessageHeader &to, SystemCallError status,
                       const char *name = nullptr) const {
    auto *server = get();
    return server ? server->fail(to, status, name) : SystemCallError::kBadFile;
  }

private:
  void reset() {
    if (shared_) {
      --shared_->calls;
      shared_.reset();
    }
  }

  std::shared_ptr<Server::Shared> shared_;
};

// A call arriving, from the dispatcher's point of view: for the rest of its scope, the call's flow
// is the thread's (see library/trace.md#flows), so the handler coroutine made inside takes it as
// its own and the calls it makes carry it. A call that came without one is given a new flow when
// round trips are traced, which its reply carries back. In a program traced for its messages, the
// flow is marked (library/trace.md#messages), so the calls the handler makes are followed. Also
// records the call arriving, under `name`, the method's "Interface.method".
//
// The generated dispatcher makes one around each method's handler, before the context takes the
// message. The flow the thread had before is restored once the handler first suspends or finishes.
class Export Arrival {
public:
  Arrival(Message &message, const char *name);
  ~Arrival() { traceSetFlow(previous_); }

  Arrival(const Arrival &) = delete;
  Arrival &operator=(const Arrival &) = delete;

private:
  uint64_t previous_;
};

// Handler arguments that know where a reply goes.
template <typename T>
concept Answerable = requires(const T &value) {
  { value.replyTarget() } -> std::same_as<ReplyTarget>;
};

// Export because unhandled_exception below is defined out of line, and every handler coroutine's
// frame calls it.
struct Export Handled {
  struct promise_type : ReadyLink {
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

    // The reference keeps the server from looking idle until this frame is gone, and lets an
    // exception thrown after the context was moved elsewhere (and the server destroyed) be dropped
    // rather than sent through a freed server.
    template <typename First, typename... Rest> void bind(First &first, Rest &...rest) {
      if constexpr (Answerable<First>) {
        auto target = first.replyTarget();
        txid_ = target.txid;
        ordinal_ = target.ordinal;
        flow_ = target.flow;
        if (target.server != nullptr) {
          server_ = ServerReference(*target.server);
        }
      } else {
        bind(rest...);
      }
    }

    ServerReference server_;
    uint32_t txid_ = 0;
    uint16_t ordinal_ = 0;
    uint64_t flow_ = 0;
  };
};
} // namespace desktop::base::rpc
