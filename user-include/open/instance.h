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
// already. A process joins once, and everything in it that takes part shares what it found: the
// window library joins as a program opens its first ordinary window, as Haiku's BApplication
// registers each application, so declaring a single instance is enough. See
// services/open.md#single-instances.
namespace desktop::open {

// One opening of an application: what it is given to act on, and the arguments it would have been
// started with, which are its own launch entry's or its own claimant's, never a caller's.
struct Opening {
  Intent intent;
  std::vector<std::string> arguments;

  // The id of the window the application is to come back to, one of its own that is asleep, for it
  // to open a window with (window::Window::open); empty for any other opening. See
  // services/restore.md.
  std::string restore;

  // In the opening an application of a single instance starts with, the ids of all its windows that
  // are asleep, that one among them, for an application that opens them together, as a browser
  // does.
  std::vector<std::string> asleep;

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

// What this process's joining its application's instance found.
struct Joined {
  // kSuccess when the process is the instance or handed its opening over; kInvalid for a program
  // that is not an installed application declaring a single instance, or one standing alone, which
  // runs as any program does; otherwise why it could not tell, as when it may not reach the Open
  // service, and it runs alone too.
  SystemCallError status = SystemCallError::kSuccess;

  // The opening went to the instance already running, so this program should end.
  bool delivered = false;
};

// The id of the window this process was opened to come back to, its first opening's `restore`, or
// empty. The window library gives it to the process's first ordinary window; a program asks to find
// what else it keeps for the window.
Export std::string restoring();

// Joins this process to its application's instance, once: later calls, from any thread, answer as
// the first did. Started by the Open service, the process takes the channel it was started with,
// which the service keeps the other end of for a single instance (and whose first opening
// takeIntent still gives). Started any other way, it claims the instance, giving `forwarded`, what
// it was asked to do, to the one already running. A process that already holds the instance by
// other means, such as a program reading its openings itself, joins without them. Waits on this
// thread for the Open service's answer.
Export Joined join(const Opening &forwarded = {});

// Keeps this process out of its application's instance: a later join answers kInvalid without
// asking, as for a test's window of its own. Does nothing once joined.
Export void standAlone();

// Hands each later opening to `handler` on `executor`, which must be the thread calling, once the
// process has joined as the instance; an empty opening is the application opened again with nothing
// to act on (Haiku's silent relaunch). The opening the process was started with comes first, unless
// takeIntent gave it already. With `replace` false, a handler already set is kept, as the window
// library's default is replaced by any the program sets. Claims the instance again, delivering
// nothing, once the Open service starts again. True while the process takes its openings.
Export bool follow(base::Executor &executor, std::function<void(Opening)> handler,
                   bool replace = true);

// Closes this process's openings, so the Open service starts another process for the next, and
// calls no handler again. Call as the program starts to stop.
Export void leave();

// Joins as join does, for a program on an executor that keeps the instance as an object: construct
// it before running the executor, end the program at once if `delivered`, and otherwise `start` it
// to be given each later opening.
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

  // Calls `opened` on the executor with each later opening, as follow does.
  void start(std::function<void(Opening)> opened);

  // Closes the openings, as leave does.
  void stop();

private:
  base::Executor &executor_;
  bool delivered_ = false;
  Opening first_;
};
} // namespace desktop::open
