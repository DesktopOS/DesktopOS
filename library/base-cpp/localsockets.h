/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Local (AF_UNIX) sockets in the descriptor table
 *   Desktop C++ Base Library
 **********************************************************/
#pragma once
#include <atomic>
#include <base/channel.h>
#include <base/readiness.h>
#include <base/system/handle.h>
#include <memory>
#include <mutex>
#include <stdint.h>
#include <string>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <vector>

// AF_UNIX sockets for files.cpp's descriptor table. A connection is a channel pair, one end in each
// socket, with no service between them; a listening socket holds a channel that the file system
// serving its name sends each connection down. Descriptors passed with SCM_RIGHTS travel as handles
// on the connection's channel. See services/local-sockets.md.
namespace desktop::files {

// What one descriptor travels as when it is passed over a local socket: a kind, and the handle that
// carries it, if it needs one. Owns the handle until it is sent or placed.
struct PassedDescriptor {
  enum class Kind : uint8_t {
    // A local socket: connected (the handle is its end of the connection) or not (no handle).
    kSocket = 1,

    // A listening local socket: the handle is the channel its connections arrive on.
    kListener = 2,

    // A descriptor holding a kernel handle (FileOperations.wrapHandle): the handle itself.
    kHandle = 3,

    // A regular file: a new File channel on it (File.clone), with the description's access mode,
    // O_APPEND and position beside it, which the receiver's description starts from.
    kFile = 4,
  };

  Kind kind = Kind::kSocket;

  // A socket's SOCK_ type.
  uint8_t type = 0;

  // A file's open flags (O_ACCMODE and O_APPEND), its position, and the device its walk reported,
  // which fstat gives as st_dev.
  uint32_t flags = 0;
  uint64_t position = 0;
  uint64_t device = 0;

  Handle handle;
  HandleRights rights;

  // What the handle is, as the kernel reported it to the receiver, so a socket is never made of
  // something that is not a channel. Unset on the sending side.
  ObjectType object = ObjectType::kNone;

  PassedDescriptor() = default;
  PassedDescriptor(const PassedDescriptor &) = delete;
  PassedDescriptor &operator=(const PassedDescriptor &) = delete;
  PassedDescriptor(PassedDescriptor &&other) noexcept;
  PassedDescriptor &operator=(PassedDescriptor &&other) noexcept;
  ~PassedDescriptor();

  // Gives up the handle, once a message has carried it away.
  Handle release() {
    auto taken = handle;
    handle = Handle();
    return taken;
  }
};

// Implemented by the descriptor table (files.cpp): a descriptor as it can be passed, with a new
// handle of its own, and a passed descriptor placed as a new one. Both return errno values;
// EOPNOTSUPP for a kind of descriptor that cannot be passed.
int passDescriptor(int descriptor, PassedDescriptor &into);
int placePassed(PassedDescriptor &&passed, int *descriptor);

// passDescriptor for a local socket alone, EOPNOTSUPP for any other descriptor: what spawn gives a
// child as itself when it is one of the child's standard streams. A file is served there instead,
// so that the child's writes move the position this process and its other children share.
int passSocket(int descriptor, PassedDescriptor &into);

// The descriptors posix_spawn places in a child above standard error, and any local socket it gives
// as a standard stream, travel together on a channel the child is given as
// kDescriptorsStartupHandle (<base/process.h>), in messages framed as they are over a local socket,
// whose bytes are the descriptor number each goes to. writeSpawned writes `passed`, to go to `at`,
// and returns the channel's other end; readSpawned takes them back. Both return errno values. The
// child's descriptor table places them when it is first used. See user-include/base/spawn.h.
int writeSpawned(std::vector<PassedDescriptor> &passed, const std::vector<int> &at,
                 Handle *channel);
int readSpawned(Handle channel, std::vector<PassedDescriptor> &passed, std::vector<int> &at);

// One AF_UNIX socket. Descriptors share it, as they share an open file description, and a thread
// sending, receiving or waiting holds a reference, so it can outlive every descriptor.
//
// A socket starts unconnected and changes state at most twice, under its lock: unconnected to
// bound, bound to listening, or unconnected to connected. Its channel never changes once set, so
// the sending and receiving paths read it without the lock.
// The user bits shutdown() sets on a connected socket's channel end, which are readiness's
// (base/readiness.h): a read would return zero at once, a write would fail with EPIPE at once, and
// both directions shut is a hang-up, as Linux's poll() reports it.
inline constexpr uint32_t kShutRead = base::kReadinessReadable;
inline constexpr uint32_t kShutWrite = base::kReadinessWritable;

class LocalSocket {
public:
  explicit LocalSocket(int type) : type_(type) {}
  LocalSocket(const LocalSocket &) = delete;
  LocalSocket &operator=(const LocalSocket &) = delete;

  // socketpair(): two sockets, each connected to the other.
  static int pair(int type, std::shared_ptr<LocalSocket> &first,
                  std::shared_ptr<LocalSocket> &second);

  int type() const { return type_; }

  // Connects an unconnected or bound socket over `connection`, whose handle has `rights`, as
  // connect() and accept() end. `peer` is the name connected to, empty for an unnamed peer.
  // EISCONN if it already was connected, EINVAL if it is listening.
  int attach(base::Channel connection, ChannelRights rights, std::string peer);

  // Makes a bound socket a listening one, once its name's file system holds the other end of
  // `listener`, whose handle has `rights`.
  int listenOn(base::Channel listener, ChannelRights rights);

  // Records that an unconnected socket was bound: `name` as bind() was given it, which
  // getsockname() reports, and `path`, the absolute path listen() finds it at. EINVAL if it was
  // bound already, or is not unconnected.
  int bindTo(std::string name, std::string path);

  // The absolute path bind() recorded, or empty.
  std::string boundPath() const;

  // Whether nothing has been done with the socket yet: no bind, connect or listen.
  bool fresh() const;

  bool listening() const;
  bool connected() const;

  // Takes a connection a listening socket has been sent, or waits for one, with the rights its
  // handle has: EAGAIN when the socket is nonblocking or SO_RCVTIMEO passed, EINVAL when it is not
  // listening, ECONNABORTED when the file system holding its name has gone.
  int accept(base::Channel &connection, ChannelRights &rights);

  // sendmsg() and recvmsg(). Descriptors in SCM_RIGHTS control messages go with the bytes.
  int send(const msghdr &message, int flags, ssize_t *sent);
  int receive(msghdr &message, int flags, ssize_t *received);

  int shutdown(int how);
  int name(bool peer, sockaddr *address, socklen_t capacity, socklen_t *length);
  int getOption(int level, int name, void *value, socklen_t *length);
  int setOption(int level, int name, const void *value, socklen_t length);

  // FIONREAD: the bytes queued for a stream, or the size of the next datagram.
  int pending(int *bytes);

  // What poll() and epoll watch: a handle to the channel, observe-only. No handle (always ready)
  // while the socket has none.
  int readinessSource(Handle *source);

  // This socket as a descriptor passed over another. See PassedDescriptor.
  int pass(PassedDescriptor &into);

  // O_NONBLOCK, shared by duplicates as the open file description's flags are. It is this
  // process's: another process the socket was passed to has its own.
  std::atomic<bool> nonblocking{false};

  // SO_RCVTIMEO and SO_SNDTIMEO in microseconds, or zero for none.
  std::atomic<int64_t> receiveTimeout{0};
  std::atomic<int64_t> sendTimeout{0};

private:
  enum class State { kUnconnected, kBound, kListening, kConnected };

  // The channel, once connected or listening; invalid before. Read without the lock once `state_`
  // says it is set.
  base::ChannelRef channel() const;

  int sendStream(const msghdr &message, int flags, size_t total,
                 std::vector<PassedDescriptor> &passed, ssize_t *sent);
  int sendRecord(const msghdr &message, int flags, size_t total,
                 std::vector<PassedDescriptor> &passed, ssize_t *sent);
  // `control` is the room the caller's control buffer has.
  int receiveStream(msghdr &message, int flags, socklen_t control, ssize_t *received);
  int receiveRecord(msghdr &message, int flags, socklen_t control, ssize_t *received);

  // Writes one message, waiting for room unless the socket or `flags` say not to, until
  // SO_SNDTIMEO from `started`. Zero, EAGAIN, EPIPE or ENOBUFS.
  int write(const void *bytes, size_t size, const Handle *handles, size_t count, int flags,
            int64_t started);

  // Takes the message carrying descriptors at the head of the channel, whose size and handle count
  // a look at it reported, or copies it for MSG_PEEK. Its bytes go to the iovecs from byte `skip`,
  // at most `room` of them, and its descriptors into the control buffer, which has room for
  // `control` bytes. Returns the bytes copied, or -1 if another reader took the message first.
  ssize_t takePassed(msghdr &message, socklen_t control, size_t skip, size_t room, bool peek,
                     size_t size, size_t handles, bool &truncated);

  // Waits for `signals` on the channel until the timeout from `started` passes. Zero, or EAGAIN
  // once it has.
  int wait(uint32_t signals, int64_t started, int64_t timeout);

  bool blocking(int flags) const;

  const int type_;

  mutable std::mutex lock_;
  std::atomic<State> state_{State::kUnconnected};
  base::Channel channel_;
  std::string name_;
  std::string path_;
  std::string peer_;

  // The rights the channel's handle has, which a duplicate passed on keeps.
  ChannelRights rights_ = ChannelRights::kAll;

  // Whether this is one of a socketpair(), whose peer is this process.
  bool paired_ = false;

  // Whether the socket is shut down for reading or writing (kShutRead or kShutWrite): by this
  // process, or by any other holder, whose shutdown the channel end's bits record. Reads the bits
  // only when this process has not shut it down itself, so call it where waiting is next.
  bool shut(uint32_t which) const;

  // shutdown()'s in this process, set once each, or found already set on the end by attach().
  std::atomic<bool> readShut_{false};
  std::atomic<bool> writeShut_{false};

  // One receiver at a time in this process, as Linux takes a socket's lock for a read, so the runs
  // of bytes one recvmsg takes from several messages are consecutive. Not held while waiting.
  // Sends need nothing: each message is written whole, and descriptors go in the same message as
  // the byte they arrive with.
  std::mutex receiveLock_;
};
} // namespace desktop::files
