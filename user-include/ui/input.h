#pragma once
#include <optional>
#include <string>
#include <string_view>
#include <ui/commands.h>
#include <ui/controls.h>
#include <utility>
#include <vector>
#include <window/window.h>

namespace desktop::ui {
// Recognizes the input that asks to go back or forward (library/ui/commands.md#standard-ids): a
// pointer's side button as it comes up, and a touchpad's fingers lifting from a swipe across. Input
// uses one for its unclaimedCommand; a surface that takes its events before a tree does, as a
// launcher's panel, keeps its own.
class Export BackForward {
public:
  // "back" or "forward" if the event finishes asking for it, otherwise empty. Pass it every event.
  std::string_view accept(const window::Event &event);

  // Whether the event is a press or release of a side button.
  static bool side(const window::Event &event);

private:
  // How far a touchpad's scroll has gone across and down since its fingers began it, in 120ths of
  // a detent, while they are still on it.
  std::optional<std::pair<int32_t, int32_t>> swipe_;
};

// Window input and standard editing requests, with US physical-key text entry and text inserted
// without a key. Text composition needs a separate protocol.
class Export Input {
public:
  // Pass the most recently opened popup's trigger, retaining it after closure. A press that
  // dismisses that popup is consumed on its trigger so it cannot reopen on press or release.
  bool accept(Tree &tree, const window::Event &event, const Id &popupTrigger = {});

  // The chord the event accept last took made that nothing in the tree used, for the window's
  // commands (library/ui/commands.md#keys): a key press or repeat no control took, or a standard
  // request, Super and its key, with no text to act on. Empty for any other event.
  const std::optional<ChordPress> &unclaimed() const { return unclaimed_; }

  // The id of the standard command the event accept last took asks for, for the window's commands
  // to run if it has one (library/ui/commands.md#standard-ids): "back" or "forward" when the
  // pointer's side button of that name came up, when a touchpad's fingers lifted from a swipe
  // across, which nothing in the tree scrolls, or for Alt+Left or Alt+Right, if no control took it
  // and it is no command's own (unclaimed). Empty for any other event.
  std::string_view unclaimedCommand() const { return unclaimedCommand_; }
  // The owning input coroutine services clipboard work after each event. The answer reports
  // whether editing changed (copy returns false). No detached tasks are created. Keep this Input,
  // Tree and Window alive until the call completes or drains.
  bool clipboardPending() const { return clipboard_.has_value() || !copies_.empty(); }
  base::Async<bool> clipboard(Tree &tree, window::Window &window);

  // Writes text a control asked to have copied (Tree::takeCopy) at the next clipboard(), joining
  // the clipboard's history as `keep` says.
  void copy(std::string text, window::ClipboardKeep keep = window::ClipboardKeep::kHistory);

  // What Super+Shift+O asked to be opened: the focused text field's selection, or all of it when
  // nothing is selected, which the owner sends to Open.plumb. Taken once. See
  // services/open.md#plumbing.
  bool plumbPending() const { return plumb_.has_value(); }
  std::string takePlumb() { return std::exchange(plumb_, std::nullopt).value_or(std::string()); }

  // A drag over the window (library/ui/README.md#drag-and-drop): accept asks the tree what a drop
  // where the drag is would do, and the owning input coroutine then answers the compositor with
  // drag(), which also reads what a drop holds and gives it to the tree. Pending as clipboard work
  // is, and kept alive the same way. The answer reports whether the drop changed anything.
  bool dragPending() const { return answer_.has_value() || dropping_.has_value(); }
  base::Async<bool> drag(Tree &tree, window::Window &window);
  // Asks the tree again where the drag last was, as after a table scrolled under it, and whether
  // that changed how anything looks; an answer that changed is pending for drag().
  bool redrag(Tree &tree);

private:
  struct ClipboardRequest {
    Tree::Edit kind;
    TextTarget target;
  };
  std::optional<ClipboardRequest> clipboard_;
  std::vector<std::pair<std::string, window::ClipboardKeep>> copies_;
  uint64_t clipboardGeneration_ = 0;
  std::optional<std::string> plumb_;
  // The drag over the window: what it offers, where it last was, the answer to send and the one
  // sent, and a drop whose items are still to be read.
  struct Dropping {
    float x = 0, y = 0;
    uint8_t action = 0;
  };
  bool dragOver(Tree &tree, float x, float y, bool entered);
  std::optional<DragOffer> offer_;
  float dragX_ = 0, dragY_ = 0;
  std::optional<uint8_t> answer_;
  uint8_t answered_ = 0;
  std::optional<Dropping> dropping_;
  uint64_t clickTime_ = 0;
  int32_t clickX_ = 0, clickY_ = 0;
  unsigned clicks_ = 0;
  Id clickField_;
  bool leftShift_ = false, rightShift_ = false;
  bool leftControl_ = false, rightControl_ = false, leftAlt_ = false, rightAlt_ = false;
  std::optional<ChordPress> unclaimed_;
  std::string_view unclaimedCommand_;
  BackForward going_;
};

// The chords a window's input makes, for a program that draws itself and has no tree to offer them
// to first, as the Terminal: it follows the modifiers as Input does, and gives each press or repeat
// of a key other than a modifier, and each standard request the compositor sends for a Super key,
// as the chord it makes, for the program's commands (Commands::press).
class Export ChordReader {
public:
  std::optional<ChordPress> accept(const window::Event &event);

  // Whether Control is held, as for a turn of the wheel.
  bool control() const { return leftControl_ || rightControl_; }

private:
  bool leftShift_ = false, rightShift_ = false;
  bool leftControl_ = false, rightControl_ = false, leftAlt_ = false, rightAlt_ = false;
};

// A window's commands as the compositor knows them (window::Window::setCommands), for the launcher
// to find while the window is current and the guide to the keys to list, and the commands the
// launcher chose, which arrive as `command` events. The owner sends them as Input's clipboard work
// is done: while pending(), one coroutine at a time awaits send(). A WindowHost given commands does
// this itself; a program that draws itself keeps one. See
// library/ui/commands.md#outside-the-window.
class Export CommandExport {
public:
  explicit CommandExport(Commands &commands) : commands_(commands) {}

  // Whether the commands changed since the compositor was last told them.
  bool pending() const { return !sending_ && commands_.generation() != sent_; }

  // Tells the compositor the commands as they are now. False if it refused them, which it logs; a
  // later change is told again.
  base::Async<bool> send(window::Window &window);

  // Runs the command a `command` event names, if the window has it and it is enabled. Whether the
  // event was one.
  bool accept(const window::Event &event);

  // The commands as the compositor is told them: at most window::kMaximumCommands, each with the
  // keys that run it now.
  static std::vector<window::Command> described(const Commands &commands);

private:
  Commands &commands_;
  uint64_t sent_ = ~uint64_t{0};
  std::vector<window::Command> told_;
  bool sending_ = false;
};
} // namespace desktop::ui
