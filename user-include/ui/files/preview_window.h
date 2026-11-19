#pragma once
#include "include/core/SkImage.h"
#include "include/core/SkRefCnt.h"
#include <cstdint>
#include <desktop/export.h>
#include <functional>
#include <locale/locale.h>
#include <optional>
#include <string>
#include <ui/commands.h>
#include <ui/controls.h>
#include <ui/editor/document.h>
#include <ui/files/browser.h>
#include <vector>

namespace desktop::window {
struct Event;
}

// A window showing the file selected in a browser, which Space opens and closes, and which follows
// the selection while it is open: the picture a file holds, a pixel to a device pixel, or the text
// it holds, or a large picture of the file or folder with its name, size and time. It sizes itself
// to what it shows, within the screen, until a person resizes it. It is a modeless dialog of the
// browser's window, so the browser keeps the keyboard and the pointer. It decodes nothing itself:
// it asks its owner to (see ui/files/preview.h), and the owner gives the answer back, so it runs in
// the build machine's tests. See library/ui/files.md#previews.
namespace desktop::ui::files {

// A picture decoded for a preview, or the text a file holds, or why there is neither.
struct Preview {
  // What it is shown as.
  enum class Kind : uint8_t {
    Picture,
    Animation, // Pictures shown one after another; `image` is the first.
    Text,
    Font,     // A picture of a specimen of the font.
    Document, // Pages, each a picture; `image` is the one shown.
    Sound,    // A recording, which plays; `image` is the picture it carries, if any.
    Listing,  // An archive, shown as its `entries`.
    Carried,  // The picture a document or book carries of itself: a thumbnail or a cover.
    Video,    // A film, which plays; `image` is the picture it shows now.
  };

  enum class Status : uint8_t {
    Decoded,
    Missing,  // The file is not there, or is not a plain file.
    Unknown,  // It is neither a picture in a format the system decodes nor text.
    TooLarge, // It is a picture too large to decode whole.
    Failed,   // It would not decode, or the helper failed or took too long.
    Stopped,  // Another decode, or stopping, ended this one first.
    Locked,   // It is a document that cannot be read without a password.
  };
  Status status = Status::Failed;

  // The format, as a person names it, such as "PNG" or "JPEG", or "Text", or empty when it is not
  // known.
  std::string format;

  // The picture's own size, upright, in pixels, which `image` may be smaller than.
  uint32_t width = 0, height = 0;

  // The pixels, upright and no larger than asked for, while Decoded.
  sk_sp<SkImage> image;

  // It has no size in pixels of its own, so it is drawn as sharply at any size: an SVG, a font's
  // specimen or a document's page.
  bool scalable = false;

  // Or the text, while Decoded: UTF-8, as far as it is, with a newline ending each line, and
  // whether it is only the start of the file, which held more than kLargestPreviewText bytes.
  std::string text;
  bool partial = false;

  Kind kind = Kind::Picture;

  // What the file calls what it holds: a font's family and style, or a document's title. Empty
  // when it says nothing.
  std::string title;

  // How many pages a document has, and which of them `image` shows, counting from zero.
  uint32_t pages = 0, page = 0;

  // A recording's artist and album, and how long it or a film plays, in milliseconds, or 0 when it
  // does not say.
  std::string artist, album;
  uint64_t length = 0;

  // What an archive holds, as far as it was listed, which `partial` says is not all of it: each
  // entry's path within it, whether it is a folder, and its size and the time it was last modified,
  // in seconds since 1970, when the archive says.
  struct Entry {
    std::string path;
    bool folder = false;
    std::optional<uint64_t> size;
    std::optional<int64_t> modified;
  };
  std::vector<Entry> entries;
};

// Where playing a recording or a film has got to.
struct Playback {
  uint64_t position = 0; // Milliseconds from the start.
  bool playing = false;
  bool ended = false;
  bool unavailable = false; // It could not play: there is no audio output.
};

// How a file is to be decoded: to no more than `width` by `height` pixels, or, for 0, as many as
// the screen the window is on has; what has no size in pixels of its own drawn at its own size, or
// with `fill` as large as fits that, as for a window a person has made that size; and a document's
// page `page` drawn first. With `settle`, the owner waits for a moment first, and decodes only if
// the window still wants it (PreviewWindow::wants), since it is asked as a person resizes the
// window and each step of their drag asks again.
struct Decoding {
  uint32_t width = 0, height = 0;
  bool fill = false;
  uint32_t page = 0;
  bool settle = false;
};

// What a person asks of what a preview shows, which the owner passes on to what shows it.
struct Asking {
  enum class Kind : uint8_t {
    Page,  // Show a document's page `page`.
    Play,  // Play a recording.
    Pause, // Stop playing it, where it is.
    Seek,  // Go to `position` milliseconds into it.
  };
  Kind kind = Kind::Page;
  uint32_t page = 0;
  uint64_t position = 0;
};

class Export PreviewWindow {
public:
  struct Options {
    // Decodes the picture at `path` as `decoding` says, or reads the text it holds, and calls
    // decoded() with the same `request`, now or later. Without it, nothing is previewed and the
    // window never opens. An owner that has stopped need not answer.
    std::function<void(std::string path, Decoding decoding, uint64_t request)> decode;

    // Ends the decode under way, or the helper kept for the file shown (an animation, a document
    // or a playing recording), as the window closing or showing another file makes it unwanted.
    // Optional.
    std::function<void()> stop;

    // Does what a person asks of what the decode `request` answered, such as showing another page,
    // and calls the window's answer for it (paged()) with the same `request`, now or later.
    // Optional: without it the window offers nothing to ask.
    std::function<void(uint64_t request, Asking asking)> ask;
  };

  // The size it shows a file's card at, in logical units.
  static constexpr float kCardWidth = 360, kCardHeight = 280;
  static constexpr const char *kPopup = "preview";

  explicit PreviewWindow(Options options);
  PreviewWindow(const PreviewWindow &) = delete;
  PreviewWindow &operator=(const PreviewWindow &) = delete;

  // Whether it can open at all: the owner decodes.
  bool available() const { return bool(options_.decode); }

  // Opens it showing `item`, or that nothing is selected, and closes it. The owner rebuilds its
  // declaration.
  void show(const Item *item);
  void close();
  bool shown() const { return shown_; }
  void toggle(const Item *item);

  // Whether its window is to be declared: once it has something to show after opening, so it
  // opens at the size of what it shows, until it closes.
  bool ready() const { return shown_ && (opened_ || !pending_); }

  // The browser's selection changed, or was listed again: shows `item` instead while it is open,
  // unless it is the same file, unchanged.
  void follow(const Item *item);

  // A decode decode() was asked for. One for a request since superseded is ignored, and one that
  // only redraws what is shown at a new size leaves it shown if it fails.
  void decoded(uint64_t request, Preview preview);

  // Whether `request` is the decode it waits for, which a later one supersedes.
  bool wants(uint64_t request) const { return request != 0 && request == pending_; }

  // An animation's next frame, or a film's next picture, for the decode `request` answered, shown
  // in place of the last. One for a request no longer shown is ignored.
  void frame(uint64_t request, sk_sp<SkImage> image);

  // A document's page `page`, asked for with Asking::Kind::Page, shown in place of the one before;
  // null when it could not be drawn, which leaves that one. One for a request no longer shown is
  // ignored.
  void paged(uint64_t request, uint32_t page, sk_sp<SkImage> image);

  // Shows a document's previous or next page, as its window's buttons do.
  void turn(int pages);

  // Where playing the recording or film the decode `request` answered has got to. One for a
  // request no longer shown is ignored.
  void played(uint64_t request, Playback playback);
  const Playback &playback() const { return playback_; }

  // Plays the recording or film shown, or pauses it, as its window's button does.
  void playOrPause();

  // How sizes and times are written: en-US by default. See Browser::conventions.
  void conventions(locale::Locale locale) { locale_ = std::move(locale); }

  // The window, a modeless dialog to attach to an element of the owner's declaration while ready().
  // `owner` guards its actions. Its caption is the name of what it shows.
  Popup popup(const Lifetime &owner);
  Element view(const Lifetime &owner);
  std::string title() const;

  // The size its window is given within `room`, for what it shows: a picture a pixel to a device
  // pixel, or text whole without wrapping, with the status line below either, as large as the
  // room allows, keeping a picture's proportions; or a card. What it showed before, while what it
  // is to show next decodes. The compositor makes a window no smaller than its frame can be. Once a
  // person has resized it (Room::resized), files are decoded for the size they gave it, and what
  // is shown is decoded again when that size would show it at more pixels than it has, or draw
  // what is scalable at another size.
  Size size(const Room &room);

  // Preview, on Space, for the owner's commands: opens the window showing the browser's selection,
  // while `focused`, the browser's table having focus, and closes it again. Space typed into the
  // table as part of a name it is looking for stays typing. See library/ui/commands.md.
  Command command(Browser &browser, bool focused);

  // The keys it answers through its owner, which has the keyboard: Escape closes it while it is
  // open. For the owner's intercept, before the owner's own handling; true when it took the event.
  bool accept(const window::Event &event);

  // What it shows: the item, if any, and the picture decoded for it, if any.
  const std::optional<Item> &item() const { return item_; }
  const Preview &preview() const { return preview_; }
  bool decoding() const { return pending_ != 0; }

private:
  // Lets go of the helper decoding for the window or kept for what it shows, if any.
  void release();
  // How the file shown is to be decoded, and asks for what is shown to be decoded again at the size
  // a person has given the window, where that would show it better.
  Decoding decoding(bool settle) const;
  void redecode();
  void redraw(Decoding decoding);
  Element card();
  Element text();
  Element pictured(const Lifetime &owner);
  Element sound(const Lifetime &owner);
  Element video(const Lifetime &owner);
  Element controls(const Lifetime &owner);
  Element listing();

  Options options_;
  locale::Locale locale_;
  bool shown_ = false, opened_ = false;
  std::optional<Item> item_;
  Preview preview_;
  // The last request made, the one not yet answered, if any, and the one whose answer is shown.
  uint64_t requests_ = 0, pending_ = 0, answered_ = 0;

  // The page asked for and not yet given, while one is.
  std::optional<uint32_t> turning_;

  // A recording's or film's playing, and its position in seconds, which its slider is bound to.
  Playback playback_;
  State<float> seconds_{0};

  // The text shown, the columns each of its lines takes, and how many rows they wrap into at the
  // columns the window last had room for.
  std::shared_ptr<editor::Document> document_;
  std::vector<uint32_t> widths_;
  uint32_t widest_ = 0;
  size_t wrappedColumns_ = 0, wrappedRows_ = 0;

  // The size last given, kept while the next decodes.
  std::optional<Size> sized_;

  // The size of its content a person gave it, in logical units, and device pixels to a unit there,
  // until it closes; and whether the decode waited for only redraws what is shown at that size.
  std::optional<Size> given_;
  float scale_ = 1;
  bool redrawing_ = false;
  // The pixels across and down the last decode asked for, 0 for the screen's.
  Size asked_;
};
} // namespace desktop::ui::files
