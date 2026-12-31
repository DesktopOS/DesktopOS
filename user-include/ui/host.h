#pragma once
#include <base/executor.h>
#include <base/timer.h>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <ui/commands.h>
#include <ui/controls.h>
#include <ui/fonts.h>
#include <ui/input.h>
#include <ui/paint.h>
#include <ui/popup.h>
#include <utility>
#include <vector>
#include <window/window.h>

namespace desktop::ui {
struct Embedded;

// Shows a declared control tree in a window and keeps it current: it routes the window's input to
// the tree, shows an overlay in a popup when its control asks, rebuilds the declaration from `view`
// after every event that changed anything, follows the cursor the tree wants, repeats held scroll
// bar parts, lays out and paints each frame at the window's scale, and presents it. Popups the
// declaration attaches to its elements (Element::popups) are shown by hosts of their own, opened,
// updated and closed as the declarations change. See library/ui/README.md#window-host.
//
// The owner opens window() however that window is shown (open, or attach), then calls start.
// Asynchronous work an action starts goes to perform, which rebuilds when it finishes. Other
// changes that do not come through this window's input, such as a service's notification, call
// invalidate. To close, call stop, wait for idle() (the idle callback, or drain), then close and
// destroy it. Nothing passed to a callback may destroy the host. Everything belongs to the
// executor's thread.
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

    // The window's commands, the owner's, which must outlive the host. The host refreshes them with
    // every rebuild of the declaration, runs the one a key no control took is bound to, the one a
    // standard request with no text to act on is, and the one a side button or swipe asks for by
    // id (library/ui/commands.md#standard-ids), and rebuilds after any of them runs,
    // wherever it was asked from. It tells the compositor of them as they change, for the launcher
    // and the guide to the keys, and runs the one a `command` event names. See
    // library/ui/commands.md.
    Commands *commands = nullptr;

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

    // Offers the window's controls to programs given `windows:automate`, which read them, give them
    // values and activate them as a person would (library/automation/README.md). Its popups offer
    // theirs as it does. Off for a window on the trusted path, whose answers only a person may
    // give: the review and key sheets and the file dialogs the Open service draws for programs.
    bool automation = true;

    // The folder a relative path sent from this window's text fields with Super+Shift+O is taken
    // from, Open.plumb's `folder`, or empty for none; and hears how the Open service answered, for
    // the owner to say what happened. See services/open.md#plumbing.
    std::function<std::string()> plumbFolder;
    std::function<void(SystemCallError)> plumbed;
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

  // For an owner giving the window another size (Window::setSize) as its declaration changes: hold
  // stops drawing, so no frame shows what was declared for one size at the other, and release, once
  // setSize has answered, rebuilds the declaration for the size the compositor gave and draws it.
  // The window shows its last frame meanwhile. Call hold before the declaration is drawn, as from
  // `view`; a hold made again while release rebuilds stands until the next release.
  void hold();
  base::Async<bool> release();

  // Runs asynchronous work an action starts, such as saving what a form edited, and rebuilds the
  // declaration when it finishes, so the view shows what the work changed. `start` makes the work:
  // anything a coroutine can await, such as a base::Async, which the host awaits where it is made,
  // on a later turn of the executor. The work counts toward idle until it finishes, so an owner
  // draining the host waits for it, and should end promptly once the owner stops, as a closed timer
  // ends a wait on it. Does nothing once stopped. See library/ui/README.md#window-host.
  template <typename Start> void perform(Start start) {
    if (!running_) {
      return;
    }
    ++work_;
    ++performing_;
    executor_.spawn(performing(std::move(start)));
  }

  // Stops drawing, input and every popup. Idempotent.
  void stop();
  bool running() const { return running_; }

  // No drawing, input, repeat or popup work remains. True before start.
  bool idle() const;

  // Stops the host and waits until it is idle. One waiter at a time.
  base::Async<bool> drain();

  // Closes the window. Call once idle, after Executor::drain when the executor is stopping.
  void close() { window_.close(); }

  // Says what the window's program is doing, as window::Window::setStatus does, in place of what
  // was said before; the latest is told to the compositor, and status() is what stands. One that
  // only says there is something to see is not kept while a person is looking at the window, and
  // ends as they look. `Options::handled` hears what a person does with it: kStatusSeen,
  // kStatusChosen and kStatusAction. See services/status.md.
  void setStatus(window::Status status);
  const window::Status &status() const { return status_; }

  // Says how the program comes back to the window after the computer restarts, as
  // window::Window::setRestore does, in place of what was said before; the latest is told to the
  // compositor. Call it as what is open in the window changes. See services/restore.md.
  void setRestore(window::Restore restore);

  // Frames presented since start.
  unsigned frames() const { return frames_; }

  // The element a tooltip is showing or waiting to show for, or empty.
  const Id &tooltipTarget() const;

  // The host showing declared popup `id` once its window has opened, or null. Its tree is current
  // as of the last declaration; a change to it is drawn once invalidate is called.
  WindowHost *popup(const Id &id);

private:
  struct Work;
  struct DragIcon;
  struct Changed;
  struct Presented;
  struct Session;
  struct Declared;
  struct Automating;
  WindowHost(base::Executor &executor, std::function<Element()> view, Fonts &fonts,
             const Pictures &pictures, const Colors &colors, Options options, WindowHost *parent);
  bool apply(Element root);
  void offer(Element content);
  void reconcile(std::vector<Declared> declared);
  void closePopup(Session &session);
  void dismissPopup(Session &session);
  void forget(Session &session);
  void end(End reason, const char *what);
  void checkIdle();
  void quiet();
  void redraw();
  void armRepeat();
  void edited();
  Session *overlaySession();
  void syncOverlay();
  void closeOverlay(Session &session);
  void overlayLost(bool focus);
  void overlayInput(bool changed);
  base::Task openOverlay(Session &session);
  static bool resizes(Session &session);
  void sizePopup(Session &session);
  base::Task resizePopup(Session &session);
  base::Task retitlePopup(Session &session);
  void refullscreen(Session &session);
  base::Task fullscreenPopup(Session &session);
  base::Task forward();
  base::Task clipboard();
  base::Task plumb(std::string text);
  void plumbIfAsked();
  // Starts a drag a control asked for (Tree::takeDrag) and draws its icon until it ends.
  void startDrag(DragOut out);
  base::Task dragging(std::shared_ptr<DragIcon> icon, DragOut out);
  void endDragIcon();
  base::Async<bool> renderOverlay();
  base::Task input();
  base::Task render();
  // Embeds a surface for each picture the last layout put here that is embedded in no window of
  // this host's, and places the embedded surfaces where it put their pictures, before the commit
  // that draws around them, forgetting those whose owners or channels have gone or that another
  // host has embedded since. See ui/image.h.
  base::Async<bool> placeEmbedded();
  // Shows the cursor the tree wants (Tree::cursor), or hides it, if that is not what it shows:
  // whether it asked.
  base::Async<bool> followCursor();
  // Says where the tree's caret is (Tree::caret), if that is not what was last said: whether it
  // did.
  base::Async<bool> followCaret();
  base::Task configure();
  base::Task repeat();
  void exportCommands();
  base::Task exporting();
  void tellStatus();
  base::Task tellingStatus();
  void tellRestore();
  base::Task tellingRestore();
  // Serves the channels programs asked for to reach the controls, as the compositor hands them
  // over, and rebuilds after one of them acted on the tree.
  base::Task offerAutomation();
  void automated();
  base::Task openPopup(Session &session);
  base::Task releasePopup(Session &session);
  template <typename Start> base::Task performing(Start start) {
    co_await start();
    performed();
  }
  void performed();

  base::Executor &executor_;
  std::function<Element()> view_;
  Fonts &fonts_;
  const Pictures &pictures_;
  const Colors &colors_;
  Options options_;

  // The host whose declaration declares this one's popup, which every rebuild goes through. Null
  // for a window the owner shows itself.
  WindowHost *parent_;
  std::unique_ptr<Element> content_; // A popup's declaration, until it starts.

  // Damage rectangles a commit lists before it lists the one around them instead.
  static constexpr size_t kDamageRectangles = 16;

  window::Window window_;
  Tree tree_;
  // The surfaces embedded in the window, by identifier, and what tells an Embedded this host
  // embedded it (Embedded::host): unique to the host, as its address may not be once it has gone.
  std::vector<std::pair<uint32_t, std::weak_ptr<Embedded>>> embedded_;
  uint64_t serial_;
  Damage damage_;
  // Reads the window's input into the tree, with the most recently opened popup's anchor as the
  // trigger whose dismissing press it consumes.
  Input input_;
  Id trigger_;
  // Declared after the window and tree it holds, so it is destroyed first.
  std::unique_ptr<TooltipPopup> tooltip_;
  // The icon of a drag this window started, while it lasts.
  std::shared_ptr<DragIcon> dragIcon_;
  base::Timer repeatTimer_;

  // Declared popups being shown, opened or released, and the IDs of those dismissed while their
  // declarations still name them.
  std::vector<std::unique_ptr<Session>> sessions_;
  std::vector<Id> dismissed_;

  std::coroutine_handle<> waiter_, drainWaiter_;
  std::vector<std::coroutine_handle<>> presentWaiters_;
  std::string_view cursor_;
  window::Rectangle caret_;
  std::optional<uint32_t> backdrop_;
  unsigned work_ = 0, frames_ = 0;
  bool running_ = true, started_ = false, dirty_ = true, held_ = false;
  bool repeatHeld_ = false, repeatWaiting_ = false, idled_ = false;

  // This host's window shows its parent's overlay, granted this owner-relative area.
  bool showsOverlay_ = false;
  window::PopupArea placed_{};
  // Whether the window last heard it has the focus, which the overlay's popup takes from it.
  bool ownerFocused_ = true;
  // The faces' generation and the scale the tree's measure was set for.
  uint64_t measured_ = 0;
  uint32_t measuredScale_ = 0;
  // Whether the window's pixels are described as its output's preferred space, which it then draws
  // in, and the primaries of the space its buffers were last drawn in. See
  // services/color.md, The window library and the toolkit.
  bool preferred_ = false;
  display::color::Primaries drawnPrimaries_ = display::color::kSrgb;
  // What the compositor knows of the commands, and whether a coroutine is telling it. Ends the
  // host's watch of the commands with it.
  std::optional<CommandExport> exported_;
  bool exporting_ = false;

  // What the window says its program is doing, whether the compositor has yet to hear it, and
  // whether a coroutine is telling it.
  window::Status status_;
  bool statusPending_ = false;
  bool tellingStatus_ = false;

  // And how its program comes back to it, likewise, once it has said.
  std::optional<window::Restore> restore_;
  bool restorePending_ = false;
  bool tellingRestore_ = false;

  // The channels to the controls programs hold, the declarations applied since start, which
  // automation reports as its generation, and the work perform runs that has not finished.
  std::unique_ptr<Automating> automating_;
  uint64_t generation_ = 1;
  unsigned performing_ = 0;
  Lifetime lifetime_;
};
} // namespace desktop::ui
