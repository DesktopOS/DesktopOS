#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ui/editor/editor.h>
#include <ui/files/preview_pane.h>
#include <ui/image.h>

// What a preview shows of one file, with its controls. Everything here runs on the build machine;
// decoding is in preview.cpp. See library/ui/files.md#previews.
namespace desktop::ui::files {
namespace {

// How text is shown: as an editor that changes nothing and shows no caret's line or status of its
// own, its long lines wrapped.
editor::Options textOptions() {
  editor::Options options;
  options.wrap = true;
  options.highlightLine = false;
  options.statusLine = false;
  options.readOnly = true;
  return options;
}

// `element` in the middle of a row, between two spacers that share what it leaves: as wide as its
// content, which a label is not unless it says so.
Element centered(std::string key, Element element) {
  if (element.width.kind == Length::Kind::Fill) {
    element.width = content();
  }
  return row(std::move(key), {spacer("before"), std::move(element), spacer("after")});
}

// A recording's card: its width, margin and the room between its parts, the most its picture takes
// up and down, which the helper draws it within, and the side of the page shown without one.
constexpr float kSoundWidth = 400;
constexpr float kSoundInset = 12;
constexpr float kSoundGap = 6;
constexpr float kCoverSide = 200;
constexpr float kIconSide = 64;

// A film's controls, as a recording's, on a HUD panel over the foot of its picture, inset within
// the panel and the panel within the room; the least room a film is given, so they cover only part
// of it; and how long, in milliseconds of the film's playing, they stay after the pointer last
// moved over it.
constexpr float kControlsInset = 6;
constexpr float kHudMargin = 8;
constexpr float kFilmLeast = 120;
constexpr uint64_t kHudLinger = 3000;

// How wide a recording's or film's volume slider is.
constexpr float kVolumeWidth = 64;

// An archive's listing: its width, and the height of its table's header, frame included, and rows.
constexpr float kListingWidth = 560;
constexpr float kListingHeader = 26;
constexpr float kListingRow = 18;

// A time as minutes and seconds, or hours too for a long one: 4:05, 1:02:03.
std::string clock(uint64_t milliseconds) {
  auto seconds = milliseconds / 1000;
  char text[32];
  if (seconds >= 3600) {
    std::snprintf(text, sizeof(text), "%llu:%02llu:%02llu",
                  static_cast<unsigned long long>(seconds / 3600),
                  static_cast<unsigned long long>(seconds / 60 % 60),
                  static_cast<unsigned long long>(seconds % 60));
  } else {
    std::snprintf(text, sizeof(text), "%llu:%02llu", static_cast<unsigned long long>(seconds / 60),
                  static_cast<unsigned long long>(seconds % 60));
  }
  return text;
}

// Room taking a share of a column's height, to center what is between two of them.
Element filler(std::string key) {
  auto room = column(std::move(key), {});
  room.height = fill();
  return room;
}
} // namespace

PreviewPane::PreviewPane(Options options) : options_(std::move(options)) {}

void PreviewPane::show(const Item *item, uint32_t page) {
  if (!available()) {
    return;
  }
  item_.reset();
  if (item) {
    item_ = *item;
  }
  preview_ = Preview();
  preview_.page = page;
  turning_.reset();
  playback_ = Playback();
  heard_ = false;
  stirred_ = 0;
  seconds_.set(0);
  document_.reset();
  release();
  if (item_ && !item_->folder) {
    pending_ = ++requests_;
    auto decoding = this->decoding(false);
    asked_ = {static_cast<float>(decoding.width), static_cast<float>(decoding.height)};
    options_.decode(item_->path, decoding, pending_);
  }
}

// For the size the pane was given, where it was: its pixels but for the status line, with what is
// scalable drawn to fill them. Otherwise as many as the screen has.
Decoding PreviewPane::decoding(bool settle) const {
  Decoding decoding;
  decoding.settle = settle;
  decoding.page = turning_.value_or(preview_.page);
  if (given_) {
    decoding.width = static_cast<uint32_t>(std::max(1.0f, std::floor(given_->width * scale_)));
    decoding.height = static_cast<uint32_t>(
        std::max(1.0f, std::floor(std::max(0.0f, given_->height - below()) * scale_)));
    decoding.fill = true;
  }
  return decoding;
}

Decoding PreviewPane::upcoming() const {
  auto next = decoding(false);
  next.page = 0;
  return next;
}

// What is shown again, at the size the pane was given, where that shows it better: a picture
// decoded smaller than it is, which the pane would show larger than it was decoded, or
// anything scalable that would be drawn at another size. What it shows stays until the answer
// comes, and if that fails.
void PreviewPane::redecode() {
  // A film is drawn larger or smaller as it plays rather than started again.
  if (!given_ || !item_ || item_->folder || preview_.status != Preview::Status::Decoded ||
      !preview_.image || preview_.kind == Preview::Kind::Sound ||
      preview_.kind == Preview::Kind::Video) {
    return;
  }
  // A file still decoding for the first time is looked at again once it answers.
  if (pending_ && !redrawing_) {
    return;
  }
  auto decoding = this->decoding(true);
  auto width = static_cast<float>(preview_.image->width());
  auto height = static_cast<float>(preview_.image->height());
  auto grows = std::min(static_cast<float>(decoding.width) / width,
                        static_cast<float>(decoding.height) / height);
  // By two pixels or more along its longer side, so rounding never asks again.
  auto changes = std::abs(grows - 1) * std::max(width, height) >= 2;
  auto smaller = preview_.image->width() < static_cast<int>(preview_.width) ||
                 preview_.image->height() < static_cast<int>(preview_.height);
  if (!changes || (!preview_.scalable && (grows < 1 || !smaller))) {
    return;
  }
  redraw(decoding);
}

// Asks for what is shown to be decoded again, superseding any such decode already asked for.
void PreviewPane::redraw(Decoding decoding) {
  redrawing_ = true;
  pending_ = ++requests_;
  asked_ = {static_cast<float>(decoding.width), static_cast<float>(decoding.height)};
  options_.decode(item_->path, decoding, pending_);
}

void PreviewPane::release() {
  // The helper outlives its answer while it shows an animation, a document or a recording, which
  // would otherwise go on playing.
  if ((pending_ || answered_) && options_.stop) {
    options_.stop();
  }
  pending_ = 0;
  answered_ = 0;
  redrawing_ = false;
  embedded_.reset();
}

void PreviewPane::clear() {
  item_.reset();
  preview_ = Preview();
  turning_.reset();
  playback_ = Playback();
  heard_ = false;
  seconds_.set(0);
  document_.reset();
  sized_.reset();
  given_.reset();
  release();
}

void PreviewPane::decoded(uint64_t request, Preview preview) {
  if (request == 0 || request != pending_) {
    return;
  }
  pending_ = 0;
  auto redrawn = std::exchange(redrawing_, false);
  if (redrawn && preview.status != Preview::Status::Decoded) {
    // What was shown stays, though its helper, which a new decode ends, is gone.
    answered_ = 0;
    turning_.reset();
    return;
  }
  // A page turned to while it was drawn again is asked of the new helper.
  auto turning = redrawn ? turning_ : std::nullopt;
  answered_ = request;
  preview_ = std::move(preview);
  embedded_.reset();
  turning_.reset();
  if (preview_.status == Preview::Status::Decoded && !preview_.image && !preview_.text.empty()) {
    document_ = std::make_shared<editor::Document>(preview_.text);
    widths_ = editor::widths(*document_, textOptions().tabWidth);
    widest_ = widths_.empty() ? 0 : *std::max_element(widths_.begin(), widths_.end());
    wrappedColumns_ = 0;
  }
  if (turning && *turning != preview_.page && preview_.kind == Preview::Kind::Document &&
      options_.ask) {
    turning_ = turning;
    options_.ask(answered_, {.kind = Asking::Kind::Page, .page = *turning});
  }
  // The window was resized again while this decoded.
  auto now = decoding(false);
  if (now.width != asked_.width || now.height != asked_.height) {
    redecode();
  }
}

void PreviewPane::frame(uint64_t request, sk_sp<SkImage> image) {
  if (request == 0 || request != answered_ || !image ||
      preview_.status != Preview::Status::Decoded || preview_.kind != Preview::Kind::Animation) {
    return;
  }
  preview_.image = std::move(image);
}

void PreviewPane::embed(uint64_t request, std::shared_ptr<Embedded> embedded) {
  if (request == 0 || request != answered_ || preview_.kind != Preview::Kind::Video) {
    return;
  }
  embedded_ = std::move(embedded);
}

void PreviewPane::paged(uint64_t request, uint32_t page, sk_sp<SkImage> image) {
  if (request == 0 || request != answered_ || preview_.kind != Preview::Kind::Document ||
      turning_ != page) {
    return;
  }
  turning_.reset();
  if (image) {
    preview_.image = std::move(image);
    preview_.page = page;
  }
}

bool PreviewPane::turn(int pages) {
  if (!options_.ask || !answered_ || preview_.kind != Preview::Kind::Document ||
      preview_.status != Preview::Status::Decoded) {
    return false;
  }
  auto from = static_cast<int64_t>(turning_.value_or(preview_.page));
  auto to = std::clamp<int64_t>(from + pages, 0, static_cast<int64_t>(preview_.pages) - 1);
  if (to == from) {
    return false;
  }
  turning_ = static_cast<uint32_t>(to);
  // While the page shown is being drawn again, the helper drawing it is to draw this one instead.
  if (redrawing_) {
    redraw(decoding(false));
    return true;
  }
  options_.ask(answered_, {.kind = Asking::Kind::Page, .page = *turning_});
  return true;
}

std::optional<uint32_t> PreviewPane::page() const {
  if (preview_.kind != Preview::Kind::Document || preview_.status != Preview::Status::Decoded) {
    return std::nullopt;
  }
  return turning_.value_or(preview_.page);
}

void PreviewPane::played(uint64_t request, Playback playback) {
  if (request == 0 || request != answered_ ||
      (preview_.kind != Preview::Kind::Sound && preview_.kind != Preview::Kind::Video)) {
    return;
  }
  // A recording that could not play stays so until it does, whatever the helper says of where it
  // waits.
  auto unavailable = playback.unavailable || (playback_.unavailable && !playback.playing);
  playback_ = playback;
  playback_.unavailable = unavailable;
  heard_ = true;
  // Going back, as a film played again from its start does, counts as being stirred there.
  stirred_ = std::min(stirred_, playback.position);
  if (embedded_) {
    embedded_->showing = playback.showing;
  }
  seconds_.set(static_cast<float>(playback.position) / 1000.0f);
}

bool PreviewPane::playOrPause() {
  if (!options_.ask || !answered_ ||
      (preview_.kind != Preview::Kind::Sound && preview_.kind != Preview::Kind::Video) ||
      preview_.status != Preview::Status::Decoded ||
      (preview_.kind == Preview::Kind::Video && playback_.unavailable)) {
    return false;
  }
  // Shown at once, before the helper says so.
  playback_.playing = !playback_.playing;
  stir();
  options_.ask(answered_, {.kind = playback_.playing ? Asking::Kind::Play : Asking::Kind::Pause});
  return true;
}

bool PreviewPane::press(window::MediaKey key) {
  if (!plays()) {
    return false;
  }
  switch (key) {
  case window::MediaKey::kPlayPause:
    return playOrPause();
  case window::MediaKey::kStop:
    if (playback_.playing) {
      (void)playOrPause();
    }
    seek(0);
    return true;
  default:
    return false;
  }
}

std::optional<window::MediaPlayback> PreviewPane::media() const {
  if ((pending_ && !redrawing_) || (plays() && !heard_)) {
    return std::nullopt;
  }
  if (!plays()) {
    return window::MediaPlayback::kNone;
  }
  return playback_.playing ? window::MediaPlayback::kPlaying : window::MediaPlayback::kPaused;
}

void PreviewPane::stir() { stirred_ = playback_.position; }

bool PreviewPane::resting() const {
  return preview_.kind == Preview::Kind::Video && playback_.playing && !playback_.ended &&
         !playback_.unavailable && playback_.position >= stirred_ + kHudLinger;
}

void PreviewPane::seek(uint64_t milliseconds) {
  if (!options_.ask || !answered_ ||
      (preview_.kind != Preview::Kind::Sound && preview_.kind != Preview::Kind::Video) ||
      preview_.status != Preview::Status::Decoded ||
      (preview_.kind == Preview::Kind::Video && playback_.unavailable)) {
    return;
  }
  if (preview_.length) {
    milliseconds = std::min(milliseconds, preview_.length);
  }
  seconds_.set(static_cast<float>(milliseconds) / 1000.0f);
  stirred_ = milliseconds;
  playback_.position = milliseconds;
  options_.ask(answered_, {.kind = Asking::Kind::Seek, .position = milliseconds});
}

bool PreviewPane::level(float percent, bool muted) {
  percent = std::isfinite(percent) ? std::clamp(percent, 0.0f, 100.0f) : 100.0f;
  if (percent == volume_.get() && muted == muted_) {
    return false;
  }
  volume_.set(percent);
  muted_ = muted;
  // What plays now plays so too.
  if (options_.ask && answered_ && plays()) {
    options_.ask(answered_, {.kind = Asking::Kind::Volume, .volume = audible()});
  }
  return true;
}

bool PreviewPane::setVolume(float percent) {
  if (!level(percent, false)) {
    return false;
  }
  stir();
  if (options_.leveled) {
    options_.leveled();
  }
  return true;
}

bool PreviewPane::mute(bool muted) {
  if (!level(volume_.get(), muted)) {
    return false;
  }
  stir();
  if (options_.leveled) {
    options_.leveled();
  }
  return true;
}

bool PreviewPane::skip(int64_t milliseconds) {
  if (!options_.ask || !plays()) {
    return false;
  }
  auto position = static_cast<int64_t>(playback_.position) + milliseconds;
  seek(static_cast<uint64_t>(std::max<int64_t>(position, 0)));
  return true;
}

void PreviewPane::bare(bool bare) {
  if (bare == bare_) {
    return;
  }
  bare_ = bare;
  redecode();
}

float PreviewPane::below() const { return bare_ ? 0.0f : kStatusBarHeight + growth_; }

// The status line under what is shown, holding `cells` and, where the owner offers it, the Full
// Screen button, or nothing for a bare pane.
Element PreviewPane::status(const Lifetime &owner, std::vector<Element> cells) {
  if (bare_) {
    auto none = column("status", {});
    none.height = 0;
    return none;
  }
  if (options_.fullscreen) {
    const char *does = full_ ? "Leave Full Screen" : "Full Screen";
    auto button = icon("fullscreen", full_ ? Icon::LeaveFullScreen : Icon::FullScreen, does,
                       {owner.token(), options_.fullscreen});
    button.tooltip = does;
    button.width = content();
    cells.push_back(std::move(button));
  }
  return statusBar("status", std::move(cells));
}

void PreviewPane::ungive() {
  given_.reset();
  sized_.reset();
}

void PreviewPane::give(Size size, float scale, float growth) {
  scale = scale > 0 ? scale : 1.0f;
  if (size.width <= 0 || size.height <= 0 ||
      (given_ && given_->width == size.width && given_->height == size.height && scale_ == scale &&
       growth_ == growth)) {
    return;
  }
  given_ = size;
  scale_ = scale;
  growth_ = growth;
  redecode();
}

Size PreviewPane::fit(const Room &room) {
  growth_ = room.growth;
  // In whole units, held to the room.
  auto held = [&room](float width, float height) {
    return Size{std::ceil(std::min(width, room.width)), std::ceil(std::min(height, room.height))};
  };
  Size size;
  if (pending_ && sized_) {
    return *sized_;
  } else if (item_ && preview_.status == Preview::Status::Decoded &&
             preview_.kind == Preview::Kind::Sound) {
    // The card's parts, stacked: its margins, the cover or the page, the title, the artist and
    // album, the controls, and the status line.
    auto scale = room.scale > 0 ? room.scale : 1.0f;
    auto picture = preview_.image
                       ? std::min(kCoverSide, static_cast<float>(preview_.image->height()) / scale)
                       : kIconSide;
    // Each of the title, the artist and the controls grows with the text.
    auto height = 2 * kSoundInset + picture + kSoundGap + 20 + kSoundGap + 18 + kSoundGap + 24 +
                  3 * growth_ + below();
    size = held(kSoundWidth, height);
  } else if (item_ && preview_.status == Preview::Status::Decoded &&
             preview_.kind == Preview::Kind::Listing) {
    // Every entry where there is room, under the table's header and over the status line.
    auto rows = static_cast<float>(std::max<size_t>(preview_.entries.size(), 3));
    size = held(kListingWidth, kListingHeader + growth_ + rows * (kListingRow + growth_) + below());
  } else if (item_ && preview_.status == Preview::Status::Decoded && preview_.image) {
    // A pixel to a device pixel, made smaller to fit, keeping its proportions; a film wide and tall
    // enough for its controls over it.
    auto scale = room.scale > 0 ? room.scale : 1.0f;
    auto width = static_cast<float>(preview_.image->width()) / scale;
    auto height = static_cast<float>(preview_.image->height()) / scale;
    auto below = this->below();
    auto film = preview_.kind == Preview::Kind::Video;
    if (film) {
      width = std::max(width, kSoundWidth);
    }
    auto shrink =
        std::min({1.0f, room.width / width, std::max(0.0f, room.height - below) / height});
    auto across = width * shrink, down = height * shrink;
    if (film) {
      down = std::max(down, std::min(kFilmLeast, std::max(0.0f, room.height - below)));
    }
    size = held(across, down + below);
  } else if (item_ && document_) {
    // Every line whole, or wrapped at the widest the room allows, and as many rows as that makes.
    auto options = textOptions();
    auto lines = document_->lines();
    auto cell = room.cell;
    auto frame = editor::room(0, 1, lines, options, cell).width;
    // A unit spare, so the columns the editor counts in the width given are never one short.
    auto width = std::min(editor::room(widest_, 1, lines, options, cell).width + 1, room.width);
    auto columns = static_cast<size_t>(std::max(1.0f, std::floor((width - frame) / cell.width)));
    if (columns != wrappedColumns_) {
      wrappedColumns_ = columns;
      wrappedRows_ = 0;
      for (auto across : widths_) {
        wrappedRows_ += std::max<size_t>(1, (across + columns - 1) / columns);
      }
    }
    auto height = editor::room(columns, wrappedRows_, lines, options, cell).height;
    size = held(width, height + below());
  } else {
    size = held(kCardWidth, kCardHeight);
  }
  sized_ = size;
  return size;
}

std::string PreviewPane::title() const {
  if (!item_) {
    return "Preview";
  }
  return item_->name.empty() ? item_->path : item_->name;
}

// A large picture of the file or folder, with what it is called and what is known of it, in the
// middle of the window: for anything that is not a picture, and for a picture that would not
// decode, which says why.
Element PreviewPane::card() {
  std::vector<Element> lines;
  lines.push_back(filler("above"));
  if (!item_) {
    lines.push_back(
        centered("nothing-row", label("nothing", "Nothing is selected.", LabelStyle::Secondary)));
    lines.push_back(filler("below"));
    return column("card", std::move(lines));
  }

  auto page = icon("icon", item_->folder ? Icon::Folder : Icon::File, title());
  page.width = 64;
  page.height = 64;
  lines.push_back(centered("icon-row", std::move(page)));
  lines.push_back(centered("name-row", label("name", title(), LabelStyle::Heading)));
  auto line = [&lines](std::string key, std::string text) {
    lines.push_back(centered(key + "-row", label(key, std::move(text), LabelStyle::Secondary)));
  };
  // What a file is, where the helper knew without having anything of it to show, as a document
  // carrying no picture of itself.
  auto known = !pending_ && preview_.status == Preview::Status::Unknown && !preview_.format.empty();
  // A file with holes also gives what it takes on disk, where that reads differently.
  auto size = formatSize(item_->size, locale_);
  if (item_->allocated < item_->size) {
    auto taken = formatSize(item_->allocated, locale_);
    if (taken != size) {
      size += " (" + taken + " on disk)";
    }
  }
  line("kind", item_->folder ? std::string("Folder")
               : known       ? preview_.format + ", " + size
                             : size);
  if (item_->modified) {
    line("modified", "Modified " + formatTime(item_->modified, locale_));
  }
  if (!pending_) {
    auto document = preview_.kind == Preview::Kind::Document;
    auto film = preview_.kind == Preview::Kind::Video;
    switch (preview_.status) {
    case Preview::Status::TooLarge:
      line("why", document ? "This document is too large to preview."
                  : film   ? "This video is too large to preview."
                           : "This picture is too large to preview.");
      break;
    case Preview::Status::Failed:
      if (!preview_.format.empty()) {
        line("why", document ? "This document could not be read."
                    : film   ? "This video could not be played."
                             : "This picture could not be read.");
      }
      break;
    case Preview::Status::Locked:
      line("why", "This document is protected by a password.");
      break;
    case Preview::Status::Missing:
      if (!item_->folder) {
        line("why", "It is no longer there.");
      }
      break;
    default:
      break;
    }
  }
  lines.push_back(filler("below"));
  return column("card", std::move(lines), {.gap = 6});
}

// The text a file holds, scrolled and wrapped, over its length.
Element PreviewPane::text(const Lifetime &owner) {
  auto shown = editor::view("text", document_, textOptions());
  shown.width = fill();
  shown.height = fill();
  auto lines = document_->lines();
  // A final newline ends the last line rather than starting another.
  if (lines > 1 && preview_.text.ends_with('\n')) {
    --lines;
  }
  auto counted = locale_.integer(lines) + (lines == 1 ? " line" : " lines");
  std::string about = preview_.partial
                          ? "Text, the first " + counted + " of " + formatSize(item_->size, locale_)
                          : "Text, " + counted + ", " + formatSize(item_->size, locale_);
  return column("preview", {std::move(shown), status(owner, {label("about", about)})}, {.gap = 0});
}

// A picture, a pixel to a device pixel, over a status line saying what it is: its size and format,
// a font's name, or which of a document's pages it is, with buttons going to the others. In a pane
// given a size, it is made larger or smaller to fit it until it is decoded again at that size.
Element PreviewPane::pictured(const Lifetime &owner) {
  auto picture =
      image("picture", preview_.image, title(), given_ ? ImageSize::Fit : ImageSize::Pixel);
  picture.width = fill();
  picture.height = fill();
  auto room = column("room", {std::move(picture)});
  room.height = fill();
  std::vector<Element> cells;
  std::string about;
  if (preview_.kind == Preview::Kind::Carried) {
    // A thumbnail's size says nothing of the document: its title and kind do.
    about = (preview_.title.empty() ? std::string() : preview_.title + ", ") +
            (preview_.format.empty() ? std::string("Document") : preview_.format) + ", " +
            formatSize(item_->size, locale_);
  } else if (preview_.kind == Preview::Kind::Font) {
    // A specimen's size in pixels says nothing of the font: its name does.
    about = (preview_.title.empty() ? std::string("Font") : preview_.title) +
            (preview_.format.empty() ? std::string() : ", " + preview_.format) + ", " +
            formatSize(item_->size, locale_);
  } else if (preview_.kind == Preview::Kind::Document) {
    auto shown = turning_.value_or(preview_.page);
    about = "Page " + locale_.integer(shown + 1) + " of " + locale_.integer(preview_.pages) +
            (preview_.format.empty() ? std::string() : ", " + preview_.format) + ", " +
            formatSize(item_->size, locale_);
    if (options_.ask && preview_.pages > 1) {
      auto previous =
          icon("previous", Icon::Back, "Previous page", {owner.token(), [this] { turn(-1); }});
      previous.enabled = shown > 0;
      previous.tooltip = "Previous page";
      auto next = icon("next", Icon::Forward, "Next page", {owner.token(), [this] { turn(1); }});
      next.enabled = shown + 1 < preview_.pages;
      next.tooltip = "Next page";
      // In one cell, with no divider between them.
      auto turning = row("pages", {std::move(previous), std::move(next)}, {.gap = 0});
      turning.width = content();
      cells.push_back(std::move(turning));
    }
  } else {
    about = locale_.integer(preview_.width) + " × " + locale_.integer(preview_.height) +
            (preview_.format.empty() ? std::string() : " " + preview_.format) +
            (preview_.kind == Preview::Kind::Animation ? ", animated, " : ", ") +
            formatSize(item_->size, locale_);
  }
  cells.push_back(label("about", about));
  return column("preview", {std::move(room), status(owner, std::move(cells))}, {.gap = 0});
}

// A recording: the picture it carries or a page, what its tags call it, and a button playing and
// pausing it beside a slider going through it, over a status line giving its format and length.
Element PreviewPane::sound(const Lifetime &owner) {
  std::vector<Element> parts;
  if (preview_.image) {
    // A pixel to a device pixel, as the helper drew it no larger than kCoverSide units.
    parts.push_back(
        centered("cover-row", image("cover", preview_.image, "Cover", ImageSize::Pixel)));
  } else {
    auto page = icon("icon", Icon::File, title());
    page.width = kIconSide;
    page.height = kIconSide;
    parts.push_back(centered("icon-row", std::move(page)));
  }
  parts.push_back(
      centered("name-row", label("name", preview_.title.empty() ? title() : preview_.title,
                                 LabelStyle::Heading)));
  std::string by = preview_.artist;
  if (!preview_.album.empty()) {
    by += (by.empty() ? "" : " — ") + preview_.album;
  }
  parts.push_back(centered("by-row", label("by", by, LabelStyle::Secondary)));
  if (playback_.unavailable) {
    parts.push_back(centered(
        "why-row", label("why", "There is no sound output to play it on.", LabelStyle::Secondary)));
  } else if (options_.controls) {
    parts.push_back(row("controls", controls(owner)));
  }
  auto card = column("sound", std::move(parts), {.gap = kSoundGap, .inset = kSoundInset});
  card.height = fill();
  std::string about = preview_.format + (preview_.length ? ", " + clock(preview_.length) : "") +
                      ", " + formatSize(item_->size, locale_);
  return column("preview", {std::move(card), status(owner, {label("about", about)})}, {.gap = 0});
}

bool PreviewPane::plays() const {
  return item_ && preview_.status == Preview::Status::Decoded && !playback_.unavailable &&
         (preview_.kind == Preview::Kind::Sound ||
          (preview_.kind == Preview::Kind::Video && preview_.image));
}

// A button playing and pausing what plays, its symbol what pressing it does, beside a slider going
// through it and the time played and how long it is.
std::vector<Element> PreviewPane::controls(const Lifetime &owner) {
  auto length = static_cast<float>(preview_.length) / 1000.0f;
  const char *does = playback_.playing ? "Pause" : "Play";
  auto play = icon("play", playback_.playing ? Icon::Pause : Icon::Play, does,
                   {owner.token(), [this] { playOrPause(); }});
  play.enabled = bool(options_.ask);
  play.tooltip = does;
  auto position = slider("position", "Position", seconds_.bind(), 0, std::max(length, 1.0f), 1, 10,
                         {owner.token(), [this] {
                            seek(static_cast<uint64_t>(std::max(0.0f, seconds_.get()) * 1000.0f));
                          }});
  position.width = fill();
  position.enabled = options_.ask && preview_.length > 0;
  auto time = label("time", clock(playback_.position) + " / " + clock(preview_.length));
  time.width = content();
  // Muted, or turned all the way down, shows so.
  auto silent = muted_ || volume_.get() <= 0;
  const char *muting = muted_ ? "Unmute" : "Mute";
  auto speaker = icon("mute", silent ? Icon::VolumeMuted : Icon::Volume, muting,
                      {owner.token(), [this] { mute(!muted_); }});
  speaker.tooltip = muting;
  // Bound to a copy of the volume, which the slider writes before its action says so to what
  // plays.
  sliding_.set(volume_.get());
  auto loudness = slider("volume", "Volume", sliding_.bind(), 0, 100, 1, 10,
                         {owner.token(), [this] { setVolume(sliding_.get()); }});
  loudness.width = kVolumeWidth;
  loudness.tooltip = "Volume";
  std::vector<Element> parts;
  parts.push_back(std::move(play));
  parts.push_back(std::move(position));
  parts.push_back(std::move(time));
  parts.push_back(std::move(speaker));
  parts.push_back(std::move(loudness));
  return parts;
}

// A film: its picture on black, a pixel to a device pixel or smaller to fit, with its controls on a
// HUD panel over its foot, over a status line giving its size, its format and its codecs, how long
// it is and its length. The controls hide once it has played for a while with the pointer still,
// and come back as the pointer moves over it, or it pauses, ends or is sought through. It plays
// without sound where there is no output to play the sound on, and not at all, its first picture
// shown under why, where its pictures have no surface to be shown on.
Element PreviewPane::video(const Lifetime &owner) {
  auto picture = image("picture", preview_.image, title(), ImageSize::Fit, embedded_);
  picture.width = fill();
  picture.height = fill();
  std::vector<Element> layered{column("screen", {std::move(picture)})};
  auto idle = options_.controls && resting();
  if (options_.controls && !idle) {
    auto panel = hud("hud",
                     {playback_.unavailable
                          ? label("why", "The video could not be shown.", LabelStyle::Secondary)
                          : row("controls", controls(owner))},
                     {.gap = 0, .inset = kControlsInset});
    layered.push_back(
        column("over", {filler("above"), std::move(panel)}, {.gap = 0, .inset = kHudMargin}));
  }
  Layering layering{.backdrop = 0x000000};
  if (options_.controls) {
    layering.moved = {owner.token(), [this] { stir(); }};
    layering.idle = idle;
  }
  auto room = layers("room", std::move(layered), std::move(layering));
  room.height = fill();
  std::string about = locale_.integer(preview_.width) + " × " + locale_.integer(preview_.height) +
                      (preview_.format.empty() ? std::string() : " " + preview_.format) +
                      (preview_.length ? ", " + clock(preview_.length) : "") + ", " +
                      formatSize(item_->size, locale_);
  return column("preview", {std::move(room), status(owner, {label("about", about)})}, {.gap = 0});
}

// An archive's entries, in a table of their paths, sizes and times, in the archive's order, over a
// status line giving its format and how many entries it holds.
Element PreviewPane::listing(const Lifetime &owner) {
  Table table;
  table.columns = {{"name", "Name", fill()},
                   {"size", "Size", 80, true, true},
                   {"modified", "Modified", 150, false, true}};
  table.count = preview_.entries.size();
  // The entries, shared with the rows the table makes as they come into view.
  auto entries = std::make_shared<std::vector<Preview::Entry>>(preview_.entries);
  auto locale = std::make_shared<locale::Locale>(locale_);
  table.row = [entries, locale](size_t index) {
    const auto &entry = (*entries)[index];
    TableRow row;
    row.icon = entry.folder ? Icon::Folder : Icon::File;
    row.cells = {entry.path,
                 entry.size && !entry.folder ? formatSize(*entry.size, *locale) : std::string(),
                 entry.modified && *entry.modified > 0
                     ? formatTime(static_cast<uint64_t>(*entry.modified), *locale)
                     : std::string()};
    return row;
  };
  table.contents = item_ ? item_->path : std::string();
  auto shown = ui::table("entries", std::move(table));
  shown.width = fill();
  shown.height = fill();
  auto count = locale_.integer(preview_.entries.size()) +
               (preview_.entries.size() == 1 ? " item" : " items");
  std::string about = (preview_.format.empty() ? std::string("Archive") : preview_.format) + ", " +
                      (preview_.partial ? "the first " + count : count) + ", " +
                      formatSize(item_->size, locale_);
  return column("preview", {std::move(shown), status(owner, {label("about", about)})}, {.gap = 0});
}

PreviewPane::Showing PreviewPane::showing() const {
  if (item_ && preview_.status == Preview::Status::Decoded) {
    if (preview_.kind == Preview::Kind::Listing) {
      return Showing::Listing;
    }
    if (preview_.kind == Preview::Kind::Sound) {
      return Showing::Sound;
    }
    if (preview_.kind == Preview::Kind::Video && preview_.image) {
      return Showing::Video;
    }
    if (document_) {
      return Showing::Text;
    }
    if (preview_.image) {
      return Showing::Picture;
    }
  }
  return item_ && pending_ ? Showing::Waiting : Showing::Card;
}

float PreviewPane::foot() const {
  auto shown = showing();
  return shown == Showing::Waiting || shown == Showing::Card ? 0.0f : below();
}

Element PreviewPane::view(const Lifetime &owner) {
  switch (showing()) {
  case Showing::Listing:
    return listing(owner);
  case Showing::Sound:
    return sound(owner);
  case Showing::Video:
    return video(owner);
  case Showing::Text:
    return text(owner);
  case Showing::Picture:
    return pictured(owner);
  case Showing::Waiting:
    // What is to come shows nothing until it has decoded, which is soon, rather than a card for a
    // moment first.
    return column("preview", {filler("waiting")});
  case Showing::Card:
    break;
  }
  auto shown = card();
  shown.height = fill();
  return column("preview", {std::move(shown)}, {.gap = 0, .inset = 8});
}

} // namespace desktop::ui::files
