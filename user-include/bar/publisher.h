/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Publishing a bar item
 *   Desktop Bar Library
 **********************************************************/
#pragma once
#include <bar/item.h>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/waiters.h>
#include <desktop/export.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// A service's side of the BarItem interface: it publishes what its item shows, and the publisher
// serves that to the Shell and passes on what the person does with it. See library/bar/README.md.
namespace desktop::bar {

// What an item does when it is used. Each call is made only for something the state last published
// offers: an entry it has, a button of its time-critical status, the icon of an item whose popup is
// Popup::Action, the level of one whose popup is Popup::Level, or one of that level's toggles or
// choices. The rest are refused before they arrive here, so an item implements only the calls its
// state offers.
class Export Actions {
public:
  virtual ~Actions();

  // The Shell showed the menu `menu`, as the popup opened or in place of another, or with an empty
  // `menu` opened the level's slider.
  virtual void opened(std::string menu);

  // A person dismissed the time-critical status, which the item no longer shows.
  virtual void dismissed();

  // An entry was chosen, or a button of the time-critical status, whose id `entry` then is, or with
  // an empty entry, the icon pressed. A form for the Shell to show, or
  // an empty one.
  virtual base::Async<Form> activate(std::string entry);

  virtual void setLevel(double value);
  virtual void setToggle(std::string toggle, bool on);
  // One of the level's choices was selected.
  virtual void choose(std::string choice);

  // A form the item gave was submitted. An empty form closes the dialog; another is shown in its
  // place, as one saying why the submission failed. A secret field's value is in `values`, which
  // the item should clear once it has used it.
  virtual base::Async<Form> submit(std::string form, std::vector<Value> values);
};

// Serves one item's state to every connection a Provider.connect hands over for its name, and
// passes their calls to its Actions. Runs on one executor, which must be the thread that publishes.
class Export Publisher {
public:
  Publisher(base::Executor &executor, Actions &actions);
  ~Publisher();

  Publisher(const Publisher &) = delete;
  Publisher &operator=(const Publisher &) = delete;

  // Serves a caller's channel. `ended`, if given, runs on the executor once the caller has closed
  // its end, as an application does to put its item on the bar again
  // (README.md#items-of-applications).
  void connect(base::Channel client, std::function<void()> ended = {});

  // Closes every connection, which takes an application's item off the bar, without calling their
  // `ended`. The publisher may be destroyed once idle(), when the calls under way have ended.
  void disconnect();
  bool idle();

  // What the item shows from now on. Callers following it are answered if it changed. Its
  // `announced` is the publisher's own; see announce. A status that a person has seen or dismissed
  // is not shown again until another, or none, has been published.
  void publish(State state);

  // Asks the Shell to show the item's notice, which says what a key just did to it, as the state
  // now describes it.
  void announce();

  const State &state() const { return state_; }

  // Whether a caller, the Shell, is connected, and so whether a notice would be seen.
  bool watched() const;

  struct Connection;

private:
  void changed();
  void reap();
  // Ends a status that only waited to be seen.
  void seen();
  // Stops showing the status.
  void settle();

  base::Executor &executor_;
  Actions &actions_;
  State state_;
  // The status a person has seen or dismissed, if it is still the one published last.
  window::Status settled_;
  uint64_t generation_ = 1;
  base::Waiters changes_;
  std::vector<std::unique_ptr<Connection>> connections_;
};

} // namespace desktop::bar
