#pragma once
#include "include/core/SkImage.h"
#include "include/core/SkRefCnt.h"
#include <cstdint>
#include <desktop/export.h>
#include <functional>
#include <locale/locale.h>
#include <memory>
#include <optional>
#include <string>
#include <ui/controls.h>
#include <ui/editor/document.h>
#include <ui/files/browser.h>
#include <vector>
#include <window/media.h>

// What a preview shows of one file, with its controls: the picture it holds, a pixel to a device
// pixel, or made to fit the size the pane is given; the text it holds; a recording or a film with a
// button playing it and a slider through it; a document's pages with buttons turning them; an
// archive's entries; or a large picture of the file or folder with its name, size and time. The
// preview window (preview_window.h) and the Viewer application (apps/viewer) show one. It decodes
// nothing itself: it asks its owner to (see ui/files/preview.h), and the owner gives the answer
// back, so it runs in the build machine's tests. See library/ui/files.md#previews.
namespace desktop::ui {
struct Embedded;
}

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
  // It could not play: for a recording, there is no audio output; for a film, the window showing
  // it could not embed a surface for its pictures, or the helper refused it.
  bool unavailable = false;
  // A film's pictures show on the surface embedded beneath its picture, so the window leaves its
  // own first picture out there (Embedded::showing in ui/image.h).
  bool showing = false;
};

// How a file is to be decoded: to no more than `width` by `height` pixels, or, for 0, as many as
// the screen the window is on has; what has no size in pixels of its own drawn at its own size, or
// with `fill` as large as fits that, as for a window a person has made that size; and a document's
// page `page` drawn first. With `settle`, the owner waits for a moment first, and decodes only if
// the pane still wants it (PreviewPane::wants), since it is asked as a person resizes the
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
    Page,   // Show a document's page `page`.
    Play,   // Play a recording.
    Pause,  // Stop playing it, where it is.
    Seek,   // Go to `position` milliseconds into it.
    Volume, // Play it `volume` percent of the way up the volume's decibel scale (audio/volume.h).
  };
  Kind kind = Kind::Page;
  uint32_t page = 0;
  uint64_t position = 0;
  float volume = 100;
};

class Export PreviewPane {
public:
  struct Options {
    // Decodes the picture at `path` as `decoding` says, or reads the text it holds, and calls
    // decoded() with the same `request`, now or later. Without it, nothing is previewed.
    // An owner that has stopped need not answer.
    std::function<void(std::string path, Decoding decoding, uint64_t request)> decode;

    // Ends the decode under way, or the helper kept for the file shown (an animation, a document
    // or a playing recording), as showing another file or nothing makes it unwanted. Optional.
    std::function<void()> stop;

    // Does what a person asks of what the decode `request` answered, such as showing another page,
    // and calls the pane's answer for it (paged()) with the same `request`, now or later.
    // Optional: without it the pane offers nothing to ask.
    std::function<void(uint64_t request, Asking asking)> ask;

    // Whether it shows a recording's and a film's controls itself: a recording's on its card, and
    // a film's on a HUD over its picture that hides while it plays with the pointer still. An owner
    // laying them on a HUD of its own (controls()), as the Viewer does, leaves them out, and the
    // film's cursor is then the owner's to hide.
    bool controls = true;

    // A person changed how loud recordings and films play (volume(), muted()) with its controls,
    // for an owner keeping it, as the Viewer does in its settings. Optional.
    std::function<void()> leveled;

    // Shows what it shows over the whole display, or no longer, as its Full Screen button at the
    // end of its status line asks: the preview window's (preview_window.h). Without it, there is no
    // such button. full() says which the button offers.
    std::function<void()> fullscreen;
  };

  // The size it shows a file's card at, in logical units.
  static constexpr float kCardWidth = 360, kCardHeight = 280;

  explicit PreviewPane(Options options);
  PreviewPane(const PreviewPane &) = delete;
  PreviewPane &operator=(const PreviewPane &) = delete;

  // Whether it can show anything: the owner decodes.
  bool available() const { return bool(options_.decode); }

  // Shows `item`, asking for it to be decoded unless it is a folder, or that nothing is selected
  // for null, ending what was shown before. A document starts at its page `page`, counted from
  // zero.
  void show(const Item *item, uint32_t page = 0);

  // Shows nothing, ending what was shown, and forgets the size it was given.
  void clear();

  // A decode decode() was asked for. One for a request since superseded is ignored, and one that
  // only redraws what is shown at a new size leaves it shown if it fails.
  void decoded(uint64_t request, Preview preview);

  // Whether `request` is the decode it waits for, which a later one supersedes.
  bool wants(uint64_t request) const { return request != 0 && request == pending_; }
  // Whether `request` is the decode whose answer it shows.
  bool shows(uint64_t request) const { return request != 0 && request == answered_; }

  // An animation's next frame, for the decode `request` answered, shown in place of the last. One
  // for a request no longer shown is ignored.
  void frame(uint64_t request, sk_sp<SkImage> image);

  // A surface the helper shows the film the decode `request` answered on, which whichever window
  // lays out the pane's picture embeds and places over it (ui/image.h); null for none, leaving the
  // first picture. One for a request no longer shown is ignored.
  void embed(uint64_t request, std::shared_ptr<Embedded> embedded);

  // A document's page `page`, asked for with Asking::Kind::Page, shown in place of the one before;
  // null when it could not be drawn, which leaves that one. One for a request no longer shown is
  // ignored.
  void paged(uint64_t request, uint32_t page, sk_sp<SkImage> image);

  // Shows a document's previous or next page, as its buttons do; false when there is none there,
  // or what is shown is not a document.
  bool turn(int pages);

  // The page of a document it shows or is turning to, counted from zero; nothing for what is not a
  // document.
  std::optional<uint32_t> page() const;

  // Where playing the recording or film the decode `request` answered has got to. One for a
  // request no longer shown is ignored.
  void played(uint64_t request, Playback playback);
  const Playback &playback() const { return playback_; }

  // Plays the recording or film shown, or pauses it, as its button does; false when nothing shown
  // plays, as a film that could not be shown playing does not.
  bool playOrPause();

  // Goes `milliseconds` into the recording or film shown, as its slider does. Its playback's
  // position is then that, until the helper says where it has got to.
  void seek(uint64_t milliseconds);

  // Goes `milliseconds` on from where the recording or film shown is, or back for a negative
  // number, no further than its start or its end; false when nothing shown plays.
  bool skip(int64_t milliseconds);

  // What a media key does here (services/windows.md#media-keys): Play/Pause as its button does, and
  // Stop pausing at the start. False for any other, and when nothing shown plays.
  bool press(window::MediaKey key);

  // What its owner reports for it (window::MediaSession) each time it declares the pane. Nothing
  // while what it is to show decodes or has yet to start, when what was reported before stands.
  std::optional<window::MediaPlayback> media() const;

  // How loud recordings and films play: a percentage of the way up the volume's decibel scale
  // (audio/volume.h), 100 by default, and whether they are muted, which keeps the percentage. It
  // lasts from one file to the next. level() sets both, as an owner restoring what a person chose
  // does; setVolume() and mute() change them as the controls do, saying so to what is playing and
  // to the owner (Options::leveled), setVolume() unmuting. audible() is how loud they play: 0 while
  // muted. Each returns whether anything changed.
  float volume() const { return volume_.get(); }
  bool muted() const { return muted_; }
  float audible() const { return muted_ ? 0.0f : volume_.get(); }
  bool level(float percent, bool muted);
  bool setVolume(float percent);
  bool mute(bool muted);

  // Whether what it shows is a recording or a film, decoded, which controls() then plays: false for
  // anything else, and for one that could not play, as a recording with no sound output to play on
  // or a film that could not be shown playing.
  bool plays() const;

  // A recording's or film's controls, as it shows them in a row: a button playing and pausing it, a
  // slider going through it, the time played and how long it is, and a button muting it beside a
  // slider setting how loud it plays. For an owner laying them on a HUD of its own
  // (Options::controls). `owner` guards their actions.
  std::vector<Element> controls(const Lifetime &owner);

  // How tall the status line under what it shows is: 0 for a bare pane, and for a card or a file
  // still decoding, which have none. An owner laying something over the pane keeps it above this.
  float foot() const;

  // Whether a film's controls are hidden: it has played on for three seconds since the pointer
  // last moved over it, or it was played or sought, and is still playing. They show again as the
  // pointer moves over it, or it pauses or ends. Its playing is the clock, so a film that stalls
  // keeps them.
  bool resting() const;

  // How sizes and times are written: en-US by default. See Browser::conventions.
  void conventions(locale::Locale locale) { locale_ = std::move(locale); }

  // Without the status line under what it shows, as a viewer shows a file full screen: its content
  // is then all of the size it is given. With it by default.
  void bare(bool bare);

  // Whether what it shows is over the whole display, so its Full Screen button
  // (Options::fullscreen) offers to leave.
  void full(bool full) { full_ = full; }
  bool full() const { return full_; }

  // Forgets the size it was given (give()), as when the room it was given goes: files are decoded
  // and shown as they are before it is given one.
  void ungive();

  // The size the pane is given, in logical units, at `scale` device pixels to a unit: files are
  // decoded for it from now on, as many of its pixels as what is shown takes, with anything
  // scalable drawn to fill them, and what is shown is decoded again where that shows it better:
  // anything scalable that would be drawn two pixels or more larger or smaller, and a picture
  // decoded smaller than it is that would be shown larger than it was decoded, never past its own
  // size. A picture is shown made smaller or larger to fit it, keeping its proportions. Until it is
  // given one, a file is decoded for as many pixels as the screen has and shown a pixel to a device
  // pixel. `growth` is the text's (Tree::textGrowth), which its status line adds.
  void give(Size size, float scale, float growth);

  // How a file shown next would be decoded, for the size the pane was given, from its first page:
  // for an owner decoding one ahead of showing it (decodeAhead in ui/files/preview.h).
  Decoding upcoming() const;

  // The size it would take within `room` to show what it shows, as a dialog sized to it is: a
  // picture a pixel to a device pixel, or text whole without wrapping, with the status line below
  // either, as large as the room allows, keeping a picture's proportions; or a card. What it showed
  // before, while what it is to show next decodes.
  Size fit(const Room &room);

  // What it shows, for an element of the owner's declaration, filling what it is given. `owner`
  // guards its actions.
  Element view(const Lifetime &owner);

  // The name of what it shows, or "Preview" for nothing.
  std::string title() const;

  // What it shows: the item, if any, and the picture decoded for it, if any.
  const std::optional<Item> &item() const { return item_; }
  const Preview &preview() const { return preview_; }
  bool decoding() const { return pending_ != 0; }

private:
  // Lets go of the helper decoding for the pane or kept for what it shows, if any.
  void release();
  // How the file shown is to be decoded, and asks for what is shown to be decoded again at the size
  // the pane is given, where that would show it better.
  Decoding decoding(bool settle) const;
  void redecode();
  void redraw(Decoding decoding);
  // The status line's height, or nothing for a bare pane.
  float below() const;
  Element status(const Lifetime &owner, std::vector<Element> cells);
  Element card();
  Element text(const Lifetime &owner);
  Element pictured(const Lifetime &owner);
  Element sound(const Lifetime &owner);
  Element video(const Lifetime &owner);
  Element listing(const Lifetime &owner);
  // Which of those view() shows, from what it shows now.
  enum class Showing : uint8_t { Listing, Sound, Video, Text, Picture, Waiting, Card };
  Showing showing() const;
  // The pointer moved over a film, or it was played or paused: its controls show for a while.
  void stir();

  Options options_;
  locale::Locale locale_;
  bool bare_ = false, full_ = false;
  std::optional<Item> item_;
  Preview preview_;
  // The surface the film shown is shown on, if it is.
  std::shared_ptr<Embedded> embedded_;
  // The last request made, the one not yet answered, if any, and the one whose answer is shown.
  uint64_t requests_ = 0, pending_ = 0, answered_ = 0;

  // The page asked for and not yet given, while one is.
  std::optional<uint32_t> turning_;

  // A recording's or film's playing, and its position in seconds, which its slider is bound to.
  Playback playback_;
  State<float> seconds_{0};
  // Whether the helper has said where playing what is shown has got to.
  bool heard_ = false;
  // How loud it plays, the copy of that its volume slider is bound to, and whether it is muted.
  State<float> volume_{100}, sliding_{100};
  bool muted_ = false;
  // Where the film's clock stood when the pointer last moved over it, or it was played, paused or
  // sought, which its controls hide a while after (resting).
  uint64_t stirred_ = 0;

  // The text shown, the columns each of its lines takes, and how many rows they wrap into at the
  // columns the pane last had room for.
  std::shared_ptr<editor::Document> document_;
  std::vector<uint32_t> widths_;
  uint32_t widest_ = 0;
  size_t wrappedColumns_ = 0, wrappedRows_ = 0;

  // The size last fitted, kept while the next decodes.
  std::optional<Size> sized_;

  // The size it was given, in logical units, and device pixels to a unit there, until it is
  // cleared; and whether the decode waited for only redraws what is shown at that size.
  std::optional<Size> given_;
  float scale_ = 1;
  // The text's growth where it was last given a size or fitted, which its rows and status line add.
  float growth_ = 0;
  bool redrawing_ = false;
  // The pixels across and down the last decode asked for, 0 for the screen's.
  Size asked_;
};
} // namespace desktop::ui::files
