#pragma once
#include <base/executor.h>
#include <base/timer.h>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <ui/controls.h>
#include <ui/fonts.h>
#include <ui/paint.h>
#include <ui/popup.h>
#include <window/window.h>

namespace desktop::ui {
// Shows a declared control tree in a window and keeps it current: it routes the window's input to
// the tree through a ControlPopup, rebuilds the declaration from `view` after every event that
// changed anything, follows the cursor the tree wants, repeats held scroll bar parts, lays out and
// paints each frame at the window's scale, and presents it. See library/ui/README.md#window-host.
//
// The owner opens window() however that window is shown (open, attach, or as another window's
// popup or dialog), then calls start. Changes that do not come through this window's input, such as
// a service's notification or the end of an asynchronous action, call invalidate. To close, call
// stop, wait for idle() (the idle callback, or drain), then close and destroy it. Nothing passed to
// a callback may destroy the host. Everything belongs to the executor's thread.
class Export WindowHost {
public:
  // Why the window stopped showing: the compositor asked it to close, its input or configuration
  // connection ended, or a frame could not be acquired, drawn or presented. The host has stopped
  // itself before the `ended` callback hears it, and logged anything but Closed.
  enum class End { Closed, Disconnected, Failed };

  struct Options {
    // Names the window in logged failures.
    std::string name = "window";

    // Tree::layout's outer padding, in logical units.
    float padding = 8;

    // Logical units along the bottom edge left out of the tree's layout, for `decorate` to draw in.
    float footer = 0;

    // Shows Element::tooltip after a hover, through a TooltipPopup.
    bool tooltips = false;

    // Sees each event before the host does, and returns true to consume it, as a surface that
    // closes when it loses focus does. It may stop the host.
    std::function<bool(const window::Event &)> intercept;

    // Hears each event the host routed, with whether it changed the tree, before the declaration is
    // rebuilt. It may change what `view` builds without calling invalidate.
    std::function<void(const window::Event &, bool changed)> handled;

    // Draws over the painted tree, in pixels; `faces.scale()` gives the scale in 120ths.
    std::function<void(SkCanvas &, Faces &, const window::Configuration &)> decorate;

    // Hears each frame presented, after frames() counts it. It may stop the host.
    std::function<void()> presented;

    // Hears the window stop showing for any reason but the owner's own stop.
    std::function<void(End)> ended;

    // Hears the host become idle after stopping.
    std::function<void()> idle;
  };

  // `fonts`, `pictures` and `colors` are the owner's and must outlive the host. A change to any of
  // them is drawn once the owner calls invalidate.
  WindowHost(base::Executor &executor, std::function<Element()> view, Fonts &fonts,
             const Pictures &pictures, const Colors &colors, Options options);
  ~WindowHost();
  WindowHost(const WindowHost &) = delete;
  WindowHost &operator=(const WindowHost &) = delete;

  window::Window &window() { return window_; }
  Tree &tree() { return tree_; }
  const Tree &tree() const { return tree_; }

  // Builds the first declaration and starts drawing and reading input. Call once window() is open.
  // The declaration is in place on return, so the owner can move focus into it. False if the
  // declaration is invalid, which also ends the window as Failed.
  bool start();

  // Rebuilds the declaration from `view` and draws it at the next frame. Does nothing once stopped.
  void invalidate();

  // Stops drawing, input and every popup. Idempotent.
  void stop();
  bool running() const { return running_; }

  // No drawing, input, repeat or popup work remains. True before start.
  bool idle() const;

  // Stops the host and waits until it is idle. One waiter at a time.
  base::Async<bool> drain();

  // Closes the window. Call once idle, after Executor::drain when the executor is stopping.
  void close() { window_.close(); }

  // Frames presented since start.
  unsigned frames() const { return frames_; }

  // Records a popup the owner opened itself, anchored on element `id`, so the press that dismisses
  // it does not reopen it. See ControlPopup::popupTrigger.
  void popupTrigger(const Id &id) { popup_.popupTrigger(id); }

  // The element a tooltip is showing or waiting to show for, or empty.
  const Id &tooltipTarget() const;

  // While quiet, tooltips are dismissed as they would appear, as while another window of the
  // owner's has the pointer's attention.
  void quietTooltips(bool quiet);

private:
  struct Work;
  struct Changed;
  void end(End reason, const char *what);
  void checkIdle();
  void quiet();
  float measure(std::string_view text);
  base::Task input();
  base::Task render();
  base::Task configure();
  base::Task repeat();

  base::Executor &executor_;
  std::function<Element()> view_;
  Fonts &fonts_;
  const Pictures &pictures_;
  const Colors &colors_;
  Options options_;
  window::Window window_;
  Tree tree_;
  // Declared after the window and tree they hold, so they are destroyed first.
  ControlPopup popup_;
  std::unique_ptr<TooltipPopup> tooltip_;
  base::Timer repeatTimer_;
  std::coroutine_handle<> waiter_, drainWaiter_;
  std::string_view cursor_;
  unsigned work_ = 0, frames_ = 0;
  bool running_ = true, started_ = false, dirty_ = true, quiet_ = false;
  bool repeatHeld_ = false, repeatWaiting_ = false, idled_ = false;
};
} // namespace desktop::ui
