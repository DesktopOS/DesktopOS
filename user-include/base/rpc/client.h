/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   RPC client
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/executor.h>
#include <base/rpc/message.h>
#include <coroutine>
#include <desktop/export.h>
#include <memory>
#include <vector>

namespace desktop::base::rpc {

// The caller's end of a channel, and what turns a reply arriving into the coroutine that asked for
// it being resumed.
//
// Replies do not arrive in the order calls were made -- a service is free to answer a cheap call
// before an expensive one it was given first -- so something has to read the channel and hand each
// reply to whoever is waiting for that transaction. That is what the reader below is, and it is why
// a call cannot simply read the channel itself: a caller that read would take a reply meant for
// another coroutine and have nowhere to put it.
//
// Like Server, this should outlive every Executor::run that could resume its reader: the reader is
// a detached coroutine holding a reference to this, and it sees stop() only where it next wakes.
// One destroyed before then ends its reader rather than being read through -- see alive_ -- but the
// reader is still a frame that has not run, and a caller that waits for finished() is one that
// knows its channel is no longer being read.
//
// One thread drives the executor. The outstanding calls below are written by whoever makes a call
// and by the reader that completes one, with nothing between them, so two threads running the same
// executor would be two threads in that vector. Making this safe for several is a lock here and an
// answer to what Executor::ready promises across threads, and neither is written yet.
class Export Client {
public:
  // Neither the channel nor the executor is owned. The channel outlives this, and closing it is
  // what stops the reader.
  Client(Executor &executor, ChannelHandle channel, uint64_t interfaceId)
      : executor_(executor), channel_(channel), interfaceId_(interfaceId) {}

  ~Client();

  Client(const Client &) = delete;
  Client &operator=(const Client &) = delete;

  // Starts the reader. Nothing may be called before this, there being nothing to complete a call.
  void start();

  // Stops the reader and fails everything still outstanding, so that no coroutine is left waiting
  // for a reply that is not coming.
  void stop();

  // Whether the reader has ended. Having asked it to stop is not enough: stop() is read where the
  // reader next wakes, and until it has woken there is still a frame with work left in it.
  // Server::finished() says the same of the other direction and for the same reason.
  //
  // What ends a reader without being asked is the far end closing, which is what a process exiting
  // does to a channel a loader was speaking to it over.
  bool finished() const { return finished_; }

  ChannelHandle channel() const { return channel_; }

  // One outstanding call, and what a reply is written into.
  //
  // Heap allocated and owned here rather than living in the awaiting coroutine's frame, because a
  // reply can arrive after whoever asked for it has gone -- the same reason Executor's Operation is
  // not in the frame either.
  struct Pending {
    uint32_t txid = 0;
    std::coroutine_handle<> waiter;
    Message reply;
    SystemCallError status = SystemCallError::kSuccess;
    bool done = false;

    // The span covering this round trip, and the name it was opened under.
    //
    // An asynchronous span rather than an ordinary one, because two calls issued from one executor
    // are both outstanding at once and do not contain each other. It lives here rather than in the
    // awaiting frame for the reason the rest of this does: a reply can arrive after whoever asked
    // for it has gone, and the span has to be closed either way.
    const char *traceName = nullptr;
    uint64_t traceSpan = 0;
  };

  // What a call resolves to: the reply, or why there is not one.
  class Result {
  public:
    Result(Message &&reply, SystemCallError status) : reply_(std::move(reply)), status_(status) {}

    bool ok() const { return status_ == SystemCallError::kSuccess; }
    SystemCallError status() const { return status_; }

    // Only meaningful when ok(). A failed call has nothing in it.
    Message &reply() { return reply_; }

  private:
    Message reply_;
    SystemCallError status_;
  };

  // Suspends until the reply to one call arrives.
  //
  // The write has already happened by the time one of these exists, so a call that could not be
  // written is ready immediately and carries the write's error rather than waiting for a reply
  // nobody is going to send.
  class Awaiter {
  public:
    Awaiter(Client &client, Pending *pending) : client_(client), pending_(pending) {}

    bool await_ready() const noexcept { return pending_->done; }
    void await_suspend(std::coroutine_handle<> handle) noexcept { pending_->waiter = handle; }
    Result await_resume();

  private:
    Client &client_;
    Pending *pending_;
  };

  // Encodes and writes a call, and hands back what to await for its reply.
  //
  // `name` is what the round trip is called in a trace, and is "Interface.method" spelled out by
  // the generated request that calls this -- the only place both halves of it are known at compile
  // time. Null traces the call as an ordinal, which is what a hand written caller gets.
  Awaiter call(uint16_t ordinal, capnp::MessageBuilder &request, const Handle *handles = nullptr,
               size_t handleCount = 0, const char *name = nullptr);

  // A call that expects nothing back. It has no transaction, so there is nothing to wait for and
  // nothing to correlate; what comes back is whether the write happened.
  SystemCallError notify(uint16_t ordinal, capnp::MessageBuilder &request,
                         const Handle *handles = nullptr, size_t handleCount = 0);

private:
  Task reader();

  // Never zero, which is what a kOneWay or kEvent carries and therefore what a call must not.
  uint32_t nextTxid();

  Pending *find(uint32_t txid);
  void release(Pending *pending);

  Executor &executor_;
  ChannelHandle channel_;
  uint64_t interfaceId_;
  uint32_t txid_ = 0;
  bool running_ = false;
  bool finished_ = false;

  // Whether this still exists, as the reader can ask it.
  //
  // The reader holds a reference to this and wakes where it was left rather than where stop() was
  // called, so a client destroyed while its reader is suspended is one the reader would resume
  // into. Shared rather than a member for the obvious reason: the answer has to outlive the thing
  // it is about. Cleared by the destructor and not by stop(), because a client that was stopped and
  // is still there is one whose reader can finish the way it always did.
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

  // Linear rather than keyed: a client has a handful of calls in flight, and a scan of a handful is
  // cheaper than the map that would avoid it.
  std::vector<std::unique_ptr<Pending>> pending_;
};
} // namespace desktop::base::rpc
