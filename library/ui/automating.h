#pragma once
#include <base/channel.h>
#include <base/waiters.h>
#include <coroutine>
#include <memory>
#include <ui/host.h>
#include <vector>

namespace desktop::ui {
// Waits for a frame to be presented, which lays out the anchors popups are placed by, and what
// automation reads.
struct WindowHost::Presented {
  WindowHost &host;
  bool await_ready() const { return host.frames_ > 0 || !host.running_; }
  void await_suspend(std::coroutine_handle<> next) { host.presentWaiters_.push_back(next); }
  void await_resume() const {}
};

// The channels to a window's controls that programs given `windows:automate` hold, each served by a
// Connection of automation.cpp's, and what their calls wait for: a change to the controls, and the
// work perform runs finishing. See library/automation/README.md.
struct WindowHost::Automating {
  explicit Automating(WindowHost &host);
  ~Automating();
  Automating(const Automating &) = delete;
  Automating &operator=(const Automating &) = delete;

  // Serves a channel the compositor handed over, and lets go of those that have ended.
  void connect(base::Channel channel);

  // The declaration was applied again, or the work perform runs has finished.
  void changed() { changes.notify(); }
  void settled() { settles.notify(); }

  // Closes every channel and ends the calls waiting on them, which the host's idle waits for.
  void stop();

  struct Connection;
  WindowHost &host;
  base::Waiters changes, settles;
  std::vector<std::unique_ptr<Connection>> connections;
};
} // namespace desktop::ui
