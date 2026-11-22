/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Watch sets in the descriptor table
 *   Desktop C++ Base Library
 **********************************************************/
#pragma once
#include <base/signal.h>
#include <base/system/handle.h>
#include <map>
#include <mutex>
#include <stdint.h>
#include <sys/epoll.h>
#include <unordered_map>
#include <utility>

// What an epoll descriptor holds, for files.cpp's descriptor table: a port, and for each registered
// descriptor a handle to its readiness source that stays bound to the port between waits, so a
// wait is one portWait however many descriptors are watched. See services/files.md#watch-sets.
namespace desktop::files {

class WatchSet {
public:
  // Creates the port. Returns an errno.
  int start();

  WatchSet() = default;
  WatchSet(const WatchSet &) = delete;
  WatchSet &operator=(const WatchSet &) = delete;

  // Closes every source, which ends their bindings, and the port once their last packets are
  // taken.
  ~WatchSet();

  // A new observe-only handle to the port, readable while packets are queued on it: the set's own
  // readiness source, for poll() or another set. Returns an errno.
  int source(Handle *into);

  // EPOLL_CTL_ADD for `descriptor`, which names the open file description `description`. Takes
  // `source` whether or not this succeeds. Returns an errno: EEXIST if the pair is registered.
  //
  // Registrations are keyed by descriptor and description together, as Linux keys them, so a
  // duplicate descriptor can be registered separately, and a number closed and reused for another
  // file is a new registration.
  int add(int descriptor, const void *description, Handle source, const epoll_event &event);

  // EPOLL_CTL_MOD and EPOLL_CTL_DEL. ENOENT if the pair is not registered.
  int modify(int descriptor, const void *description, const epoll_event &event);
  int remove(int descriptor, const void *description);

  // Removes every registration on `description`, whose last descriptor has closed.
  void forget(const void *description);

  // epoll_wait(): up to `capacity` events, waiting until `deadline` for the first. Returns an
  // errno.
  int wait(epoll_event *events, int capacity, uint64_t deadline, int *count);

private:
  // How a registration is bound, which follows from its flags and what it has reported.
  enum class Phase {
    // Level-triggered: a level binding, which the kernel offers again after each packet while the
    // source stays ready.
    kLevel,

    // EPOLLET before its first report: a one-shot level binding, so a source already ready when
    // registered reports. Its packet moves the registration to kEdge.
    kPriming,

    // EPOLLET: an edge binding, which reports when a watched signal rises.
    kEdge,

    // EPOLLONESHOT: a one-shot level binding, and kDisabled once it has reported.
    kOneShot,

    // EPOLLONESHOT after reporting: no binding until EPOLL_CTL_MOD.
    kDisabled,
  };

  struct Entry {
    // Owned, and observe-only.
    Handle source;

    uint32_t events = 0;
    epoll_data_t data{};
    Phase phase = Phase::kLevel;

    // The current binding's key, or zero with none. A new binding gets a new key, so a packet a
    // cancelled binding had already queued finds nothing under its key and is dropped.
    uintptr_t key = 0;

    // The wait that last reported this and where in its events, so a second packet in the same
    // wait adds to that event rather than reporting the registration twice.
    uint64_t reportedIn = 0;
    int reportedAt = 0;
  };

  using Registration = std::pair<int, const void *>;

  // Binds `entry` as its flags ask, from the beginning. The lock must be held. Returns an errno.
  int arm(Entry &entry);

  // Binds `entry` with `options` in `phase` under a new key. The lock must be held.
  int bind(Entry &entry, Phase phase, uint32_t options);

  // Cancels `entry`'s binding, if it has one. The lock must be held.
  void unbind(Entry &entry);

  // Unbinds `entry` and closes its source. The lock must be held.
  void release(Entry &entry);

  // Handles one packet a wait took, adding an event for it if its source is ready. The lock must be
  // held. Sets `repeated` if the registration was already reported in this wait.
  void deliver(uintptr_t key, uint64_t wait, epoll_event *events, int *count, bool *repeated);

  // Guards everything below. Never held while waiting: a wait takes packets with it released, then
  // takes it to make sense of them, so another thread can add or remove registrations meanwhile.
  std::mutex lock_;

  PortHandle port_;

  // The binding each waiting thread keeps on port_ for the attention events that end its wait.
  base::SharedAttentionWatch attention_;

  std::map<Registration, Entry> entries_;
  std::unordered_map<uintptr_t, Entry *> bound_;
  uintptr_t nextKey_ = 1;
  uint64_t nextWait_ = 1;
};
} // namespace desktop::files
