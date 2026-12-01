#include <ui/files/preview_window.h>
#include <utility>

// The window showing the file selected in a browser, in a pane. Everything here runs on the build
// machine; the keys it takes through its owner are in preview.cpp. See
// library/ui/files.md#previews.
namespace desktop::ui::files {

namespace {
PreviewPane::Options offeringFullScreen(PreviewPane::Options options, PreviewWindow &window) {
  options.fullscreen = [&window] { window.fullscreen(!window.fullscreen()); };
  return options;
}
} // namespace

PreviewWindow::PreviewWindow(Options options)
    : pane_(offeringFullScreen(std::move(options), *this)) {}

void PreviewWindow::fullscreen(bool on) {
  full_ = on && shown_;
  pane_.full(full_);
}

void PreviewWindow::show(const Item *item) {
  if (!available()) {
    return;
  }
  shown_ = true;
  pane_.show(item);
}

void PreviewWindow::close() {
  if (!shown_) {
    return;
  }
  shown_ = false;
  opened_ = false;
  full_ = gaveFull_ = false;
  pane_.full(false);
  pane_.clear();
}

void PreviewWindow::toggle(const Item *item) {
  if (shown_) {
    close();
  } else {
    show(item);
  }
}

void PreviewWindow::follow(const Item *item) {
  if (!shown_) {
    return;
  }
  const auto &shown = pane_.item();
  auto same = item && shown && item->path == shown->path && item->folder == shown->folder &&
              item->size == shown->size && item->modified == shown->modified;
  if (same || (!item && !shown)) {
    return;
  }
  pane_.show(item);
}

Size PreviewWindow::size(const Room &room) {
  // Over the whole display, what it shows is decoded for the room its screen has, and once it is
  // back in its place for the room it has there.
  if (full_ && room.width < kUnbounded && room.height < kUnbounded) {
    pane_.give({room.width, room.height}, room.scale, room.growth);
    gaveFull_ = true;
  } else if (!full_ && std::exchange(gaveFull_, false)) {
    pane_.ungive();
  }
  // The size a person gave it, which what it shows is decoded for from now on.
  if (!full_ && room.resized && room.given.width > 0 && room.given.height > 0) {
    pane_.give(room.given, room.scale, room.growth);
  }
  return pane_.fit(room);
}

Popup PreviewWindow::popup(const Lifetime &owner) {
  opened_ = true;
  auto result = dialog(kPopup, title(), pane_.view(owner), kCardWidth, kCardHeight,
                       {owner.token(), [this] { close(); }});
  result.modeless = true;
  result.padding = 0;
  result.fit = [this](const Room &room) { return size(room); };
  result.fullscreen = full_;
  result.fullscreened = [this, token = owner.token()](bool full) {
    if (auto alive = token.lock(); alive && *alive) {
      full_ = full && shown_;
      pane_.full(full_);
    }
  };
  return result;
}

Command PreviewWindow::command(Browser &browser, bool focused) {
  Command command;
  command.id = "preview";
  command.title = "Preview";
  command.keywords = {"quick look", "peek", "picture", "image", "show"};
  command.chord = Chord::parse("Space").value_or(Chord());
  command.enabled = available() && (shown_ || (focused && browser.selection()));
  command.checked = shown_;
  command.run = [this, &browser] { toggle(browser.selection()); };
  return command;
}
} // namespace desktop::ui::files
