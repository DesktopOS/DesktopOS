#pragma once
#include <cstdint>
#include <desktop/export.h>
#include <string>
#include <ui/commands.h>
#include <ui/controls.h>
#include <ui/files/browser.h>
#include <ui/files/preview_pane.h>

namespace desktop::window {
struct Event;
}

// A window showing the file selected in a browser, which Space opens and closes, and which follows
// the selection while it is open, in a PreviewPane (preview_pane.h). It sizes itself to what it
// shows, within the screen, until a person resizes it, and its Full Screen button shows the file
// over the whole display. It is a modeless dialog of the browser's window, so the browser keeps the
// keyboard and the pointer. See library/ui/files.md#previews.
namespace desktop::ui::files {

class Export PreviewWindow {
public:
  using Options = PreviewPane::Options;

  static constexpr float kCardWidth = PreviewPane::kCardWidth;
  static constexpr float kCardHeight = PreviewPane::kCardHeight;
  static constexpr const char *kPopup = "preview";

  // Its pane's Full Screen button (PreviewPane::Options::fullscreen) is its own.
  explicit PreviewWindow(Options options);
  PreviewWindow(const PreviewWindow &) = delete;
  PreviewWindow &operator=(const PreviewWindow &) = delete;

  // What it shows, which the owner's decoding answers (ui/files/preview.h).
  PreviewPane &pane() { return pane_; }
  const PreviewPane &pane() const { return pane_; }

  // Whether it can open at all: the owner decodes.
  bool available() const { return pane_.available(); }

  // Opens it showing `item`, or that nothing is selected, and closes it. The owner rebuilds its
  // declaration.
  void show(const Item *item);
  void close();
  bool shown() const { return shown_; }
  void toggle(const Item *item);

  // Whether its window is to be declared: once it has something to show after opening, so it
  // opens at the size of what it shows, until it closes.
  bool ready() const { return shown_ && (opened_ || !pane_.decoding()); }

  // The browser's selection changed, or was listed again: shows `item` instead while it is open,
  // unless it is the same file, unchanged.
  void follow(const Item *item);

  // How sizes and times are written: en-US by default. See Browser::conventions.
  void conventions(locale::Locale locale) { pane_.conventions(std::move(locale)); }

  // The window, a modeless dialog to attach to an element of the owner's declaration while ready().
  // `owner` guards its actions. Its caption is the name of what it shows.
  Popup popup(const Lifetime &owner);
  std::string title() const { return pane_.title(); }

  // The size its window is given within `room`, for what it shows (PreviewPane::fit). The
  // compositor makes a window no smaller than its frame can be. Once a person has resized it
  // (Room::resized), the pane is given the size they gave it (PreviewPane::give) until it closes.
  Size size(const Room &room);

  // Preview, on Space, for the owner's commands: opens the window showing the browser's selection,
  // while `focused`, the browser's table having focus, and closes it again. Space typed into the
  // table as part of a name it is looking for stays typing. See library/ui/commands.md.
  Command command(Browser &browser, bool focused);

  // Shows what it shows over the whole display while it is open, or no longer: the dialog is
  // declared fullscreen (Popup::fullscreen), which the compositor grants while the owner's window
  // is focused. It follows the dialog's configuration, as a person's Super+Enter leaves it. The
  // pane is given the room the owner's screen has while it is, and nothing once it leaves, so the
  // window fits what it shows again.
  void fullscreen(bool on);
  bool fullscreen() const { return full_; }

  // The keys it answers through its owner, which has the keyboard: Escape leaves full screen, or
  // closes it while it is open. For the owner's intercept, before the owner's own handling; true
  // when it took the event.
  bool accept(const window::Event &event);

private:
  PreviewPane pane_;
  bool shown_ = false, opened_ = false;
  // Whether it is to be fullscreen, and whether the pane was given the screen's room for it.
  bool full_ = false, gaveFull_ = false;
};
} // namespace desktop::ui::files
