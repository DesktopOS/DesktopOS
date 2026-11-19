/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Single instances
 *   Desktop Open Library
 **********************************************************/
#pragma once
#include <base/channel.h>
#include <base/error.h>
#include <base/executor.h>
#include <desktop/export.h>
#include <functional>
#include <memory>
#include <open/intent.h>
#include <optional>
#include <string>
#include <vector>

// An application declaring `"instances": "single"` runs once: the Open service gives its running
// instance each later opening rather than starting another, and a copy started some other way, as
// from a shell, claims the instance as it starts and hands its own opening over if there is one
// already. See services/open.md#single-instances.
namespace desktop::open {

// One opening of an application: what it is given to act on, and the arguments it would have been
// started with, which are its own launch entry's or its own claimant's, never a caller's.
struct Opening {
  Intent intent;
  std::vector<std::string> arguments;

  bool empty() const { return intent.empty() && arguments.empty(); }
  bool operator==(const Opening &) const = default;
};

// Writes `opening` as one message on `channel`: kPeerClosed once the reader has gone, kNotReady
// when it has left too many unread, kInvalid when it does not fit in a message.
Export SystemCallError writeOpening(base::ChannelRef channel, const Opening &opening);

// Reads one opening from `channel`: nothing with `status` kNotReady while none is waiting,
// kPeerClosed once the writer has gone, or kBadFormat for a message that is not one.
Export std::optional<Opening> readOpening(base::ChannelRef channel, SystemCallError &status);

// What claiming the application's instance found.
struct Claim {
  // kSuccess when this program is now the instance or its opening was delivered; otherwise why
  // neither, as Open.claim answers: kInvalid for a program that is not an installed application
  // declaring a single instance, among others.
  SystemCallError status = SystemCallError::kSuccess;

  // The opening went to the instance already running, so this program should end.
  bool delivered = false;

  // Where later openings arrive, when this program is the instance.
  base::Channel openings;
};

// Asks the Open service, waiting on this thread, to make this program its application's instance,
// or to give `opening` to the one already running. `rejoin` is for an instance whose openings
// stopped because the Open service started again: nothing is delivered. Any thread may call it.
Export Claim claimInstance(const Opening &opening, bool rejoin = false);

// This program as its application's running instance, for a program on an executor: it takes the
// channel the Open service started it with (base::kIntentStartupHandle), reading the opening it was
// started with, or else claims the instance, giving `forwarded` to the one already running.
//
// Construct it before running the executor, end the program at once if `delivered`, and otherwise
// `start` it to be given each later opening. An instance whose openings close because the Open
// service started again claims again with `rejoin`. Stop before the executor stops, as with other
// executor-owned work: stopping closes the openings, so the Open service starts another process for
// the next.
class Export Instance {
public:
  Instance(base::Executor &executor, const Opening &forwarded = {});
  ~Instance();

  Instance(const Instance &) = delete;
  Instance &operator=(const Instance &) = delete;

  // The opening went to the instance already running: end without doing anything.
  bool delivered() const { return delivered_; }

  // Whether this program holds the application's openings, as its instance.
  bool running() const;

  // The opening this program was started with by the Open service, or the empty one for a program
  // that claimed the instance itself.
  const Opening &first() const { return first_; }

  // Calls `opened` on the executor with each later opening, an empty one being the application
  // opened again with nothing to act on, which most answer by bringing their window forward. Does
  // nothing for a program that is not the instance.
  void start(std::function<void(Opening)> opened);

  // Closes the openings. `opened` is not called again.
  void stop();

  struct State;

private:
  bool delivered_ = false;
  Opening first_;
  std::shared_ptr<State> state_;
};
} // namespace desktop::open
