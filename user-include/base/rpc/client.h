/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   RPC client
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/channel.h>
#include <base/executor.h>
#include <base/rpc/message.h>
#include <coroutine>
#include <desktop/export.h>
#include <memory>
#include <utility>
#include <vector>

namespace desktop::base::rpc {

// Correlates replies with pending transactions on one channel. Has two modes, chosen by the
// constructor.
//
// On an executor, a single reader dispatches out-of-order replies to their awaiting coroutines.
// Use only on the owning executor thread; transaction and continuation state are not synchronized.
// Keep the client and dependencies alive until its reader finishes or the executor is torn down,
// and until every call made on it has resumed: stop() and the destructor hand waiting calls to the
// ready queue, and one resumed after its client is destroyed reads the client's freed records. A
// connection replaced while others may be waiting on it is shared with them for that reason.
// stop() requests shutdown; finished() confirms that the reader has ended. Writes go through an
// Outbox, so a call made while the channel is full waits for room rather than failing; see Outbox
// in <base/rpc/message.h>.
//
// Blocking, with no executor, a call is made with channelCall on the calling thread, which waits
// there for its reply: call() returns an Awaiter that is already complete, read with wait() (or
// co_await, which then never suspends). Any number of threads may call at once, since the kernel
// gives each reply to the thread whose call it answers. There is no reader, so nothing reads
// messages that answer no call; start() and stop() do nothing, and finished() becomes true once a
// call finds the far end gone. See library/executor.md#blocking-calls.
//
// The client owns its channel and closes it when destroyed, which tells the far end the connection
// is over. The executor is not owned.
class Export Client {
public:
  Client(Executor &executor, Channel channel, uint64_t interfaceId)
      : executor_(&executor), channel_(std::move(channel)),
        outbox_(std::make_unique<Outbox>(executor, channel_.handle())), interfaceId_(interfaceId) {
    outbox_->onFailure(&Client::failed, this);
  }

  // A blocking client.
  Client(Channel channel, uint64_t interfaceId)
      : channel_(std::move(channel)), interfaceId_(interfaceId) {}

  ~Client();

  Client(const Client &) = delete;
  Client &operator=(const Client &) = delete;

  // Starts the reader. Nothing may be called before this, since nothing could complete a call.
  void start();

  // Stops the reader and fails every outstanding call, so no coroutine waits for a reply that will
  // not come.
  void stop();

  // Stops and closes the channel now rather than when this is destroyed, for an owner that wants
  // the far end to see the connection end while it waits for finished(). Closing wakes a reader
  // waiting on the channel, so unlike stop() alone this needs nothing to arrive.
  void close() {
    stop();
    if (outbox_) {
      outbox_->abandon();
    }
    channel_.reset();
  }

  // Stops and gives up the channel without closing it, for a caller that keeps the connection past
  // this client, as when a client is made for one call over a channel something else holds. The
  // reader, if it is waiting on the channel, ends when the channel next reports. Anything the
  // outbox kept is still written while the channel stays open.
  Channel take() {
    stop();
    return std::move(channel_);
  }

  // Whether the reader has ended. Calling stop() is not enough: it is noticed when the reader next
  // wakes, and until then a frame still has work. Server::finished() is the same in the other
  // direction.
  //
  // The reader also ends when the far end closes, as when the process on the other end exits.
  bool finished() const { return __atomic_load_n(&finished_, __ATOMIC_ACQUIRE); }

  // Whether this client was made without an executor.
  bool blocking() const { return executor_ == nullptr; }

  // The channel, still owned here.
  ChannelHandle channel() const { return channel_.handle(); }

  // One outstanding call and its reply.
  //
  // Heap-allocated and owned here rather than in the awaiting coroutine's frame, since a reply can
  // arrive after the caller is gone (as with Executor's Operation).
  struct Pending {
    uint32_t txid = 0;
    std::coroutine_handle<> waiter;
    Message reply;
    SystemCallError status = SystemCallError::kSuccess;
    bool done = false;

    // The trace span for this round trip and its name.
    //
    // Asynchronous rather than nested, since calls from one executor overlap. Stored here for the
    // same reason as the rest: the reply can arrive after the caller is gone, and the span must be
    // closed either way.
    const char *traceName = nullptr;
    uint64_t traceSpan = 0;
  };

  // The outcome of a call: the reply, or why there is none.
  class Result {
  public:
    Result(Message &&reply, SystemCallError status) : reply_(std::move(reply)), status_(status) {}

    bool ok() const { return status_ == SystemCallError::kSuccess; }
    SystemCallError status() const { return status_; }

    // Only valid when ok().
    Message &reply() { return reply_; }

  private:
    Message reply_;
    SystemCallError status_;
  };

  // Suspends until the reply to one call arrives.
  //
  // The write was already attempted when this is created, so a failed write is ready immediately
  // with the write's error. A call the outbox kept for a full channel counts as written. A blocking
  // client's call is complete when this is created, and holds its result.
  class Export Awaiter {
  public:
    Awaiter(Client &client, Pending *pending, bool sent)
        : client_(client), pending_(pending), sent_(sent) {}
    Awaiter(Client &client, Message &&reply, SystemCallError status, bool sent)
        : client_(client), reply_(std::move(reply)), status_(status), sent_(sent) {}
    Awaiter(Awaiter &&) = default;

    // Whether the channel write succeeded, which moved the call's handles out of this process. A
    // generated request releases its handle fields when this is true and keeps them when it is
    // false; a direct caller of call() does the same with its own owners. A later service error,
    // cancellation or malformed reply does not change who owns those handles.
    bool sent() const noexcept { return sent_; }

    bool await_ready() const noexcept { return !pending_ || pending_->done; }
    void await_suspend(std::coroutine_handle<> handle) noexcept { pending_->waiter = handle; }
    Result await_resume();

    // The result of a blocking client's call, for a caller that is not a coroutine. A call on an
    // executor cannot be waited for this way, and terminates.
    Result wait();

  private:
    Client &client_;
    Pending *pending_ = nullptr;

    // A blocking call's result.
    Message reply_;
    SystemCallError status_ = SystemCallError::kSuccess;

    bool sent_;
  };

  // Encodes and writes a call, returning what to await for its reply.
  //
  // The call carries the thread's flow, or a new one when round trips are traced and the thread has
  // none (see library/trace.md#flows).
  //
  // `name` is the round trip's trace name, "Interface.method", supplied by the generated request
  // (the only place both parts are known at compile time). Null uses "rpc call", as for
  // hand-written callers. `flags` is kSecret for a $secret method, whose payloads a trace leaves
  // out.
  Awaiter call(uint16_t ordinal, capnp::MessageBuilder &request, const Handle *handles = nullptr,
               size_t handleCount = 0, const char *name = nullptr,
               MessageFlags flags = MessageFlags::kNone);

  // Sends a message expecting no reply. It has no transaction, so there is nothing to wait for;
  // returns whether the write succeeded. A full channel keeps it, up to the outbox's bounded
  // limits, past which it returns kNotReady. It carries a flow as a call does, and `name` and
  // `flags` are as for call(), with "rpc message" for a null name.
  SystemCallError notify(uint16_t ordinal, capnp::MessageBuilder &request,
                         const Handle *handles = nullptr, size_t handleCount = 0,
                         const char *name = nullptr, MessageFlags flags = MessageFlags::kNone);

private:
  Task reader(std::shared_ptr<bool> alive);

  // The outbox's report of a kept call that will never be written, which completes that call with
  // the reason.
  static void failed(void *client, const MessageHeader &header, SystemCallError status);

  // Never zero, which kOneWay uses.
  uint32_t nextTxid();

  Pending *find(uint32_t txid);
  void release(Pending *pending);

  // call() and notify() for a blocking client.
  Awaiter callBlocking(uint16_t ordinal, capnp::MessageBuilder &request, const Handle *handles,
                       size_t handleCount, const char *name, MessageFlags flags);

  // Null for a blocking client.
  Executor *executor_ = nullptr;
  Channel channel_;

  // After the channel, so it is destroyed first: it must not write to a closed handle. Only on an
  // executor.
  std::unique_ptr<Outbox> outbox_;

  uint64_t interfaceId_;
  uint32_t txid_ = 0;
  bool running_ = false;
  bool finished_ = false;

  // Whether this object still exists, for the reader to check.
  //
  // The reader holds a reference and resumes where it was suspended, not where stop() was called,
  // so a client destroyed while its reader is suspended would be resumed into. Shared because the
  // answer must outlive the client. Cleared by the destructor rather than stop(), since a stopped
  // client that still exists lets its reader finish normally.
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);

  // A linear list: a client has a few calls in flight, and scanning a few is cheaper than a map.
  std::vector<std::unique_ptr<Pending>> pending_;

  // Records of finished calls, kept for the next ones rather than allocated for each.
  std::vector<std::unique_ptr<Pending>> spare_;
};
} // namespace desktop::base::rpc
