#include <algorithm>
#include <cmath>
#include <ui/editor/editor.h>
#include <ui/files/preview_window.h>
#include <ui/image.h>

// The window showing the file selected in a browser. Everything here runs on the build machine;
// decoding and the keys it takes through its owner are in preview.cpp. See
// library/ui/files.md#previews.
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

// Room taking a share of a column's height, to center what is between two of them.
Element filler(std::string key) {
  auto room = column(std::move(key), {});
  room.height = fill();
  return room;
}
} // namespace

PreviewWindow::PreviewWindow(Options options) : options_(std::move(options)) {}

void PreviewWindow::show(const Item *item) {
  if (!available()) {
    return;
  }
  shown_ = true;
  item_.reset();
  if (item) {
    item_ = *item;
  }
  preview_ = Preview();
  answered_ = 0;
  turning_.reset();
  document_.reset();
  decode();
}

void PreviewWindow::decode() {
  auto wanted = item_ && !item_->folder;
  if (!wanted) {
    if (pending_ && options_.stop) {
      options_.stop();
    }
    pending_ = 0;
    return;
  }
  pending_ = ++requests_;
  options_.decode(item_->path, kPixels, kPixels, pending_);
}

void PreviewWindow::close() {
  if (!shown_) {
    return;
  }
  shown_ = false;
  opened_ = false;
  item_.reset();
  preview_ = Preview();
  answered_ = 0;
  turning_.reset();
  document_.reset();
  sized_.reset();
  if (pending_ && options_.stop) {
    options_.stop();
  }
  pending_ = 0;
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
  auto same = item && item_ && item->path == item_->path && item->folder == item_->folder &&
              item->size == item_->size && item->modified == item_->modified;
  if (same || (!item && !item_)) {
    return;
  }
  show(item);
}

void PreviewWindow::decoded(uint64_t request, Preview preview) {
  if (request == 0 || request != pending_) {
    return;
  }
  pending_ = 0;
  answered_ = request;
  preview_ = std::move(preview);
  if (preview_.status == Preview::Status::Decoded && !preview_.image && !preview_.text.empty()) {
    document_ = std::make_shared<editor::Document>(preview_.text);
    widths_ = editor::widths(*document_, textOptions().tabWidth);
    widest_ = widths_.empty() ? 0 : *std::max_element(widths_.begin(), widths_.end());
    wrappedColumns_ = 0;
  }
}

void PreviewWindow::frame(uint64_t request, sk_sp<SkImage> image) {
  if (request == 0 || request != answered_ || !image ||
      preview_.status != Preview::Status::Decoded || preview_.kind != Preview::Kind::Animation) {
    return;
  }
  preview_.image = std::move(image);
}

void PreviewWindow::paged(uint64_t request, uint32_t page, sk_sp<SkImage> image) {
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

void PreviewWindow::turn(int pages) {
  if (!options_.ask || !answered_ || preview_.kind != Preview::Kind::Document ||
      preview_.status != Preview::Status::Decoded) {
    return;
  }
  auto from = static_cast<int64_t>(turning_.value_or(preview_.page));
  auto to = std::clamp<int64_t>(from + pages, 0, static_cast<int64_t>(preview_.pages) - 1);
  if (to == from) {
    return;
  }
  turning_ = static_cast<uint32_t>(to);
  options_.ask(answered_, {.kind = Asking::Kind::Page, .page = *turning_});
}

Size PreviewWindow::size(const Room &room) {
  // In whole units, held to the room.
  auto held = [&room](float width, float height) {
    return Size{std::ceil(std::min(width, room.width)), std::ceil(std::min(height, room.height))};
  };
  Size size;
  if (pending_ && sized_) {
    return *sized_;
  } else if (item_ && preview_.status == Preview::Status::Decoded && preview_.image) {
    // A pixel to a device pixel, made smaller to fit, keeping its proportions.
    auto scale = room.scale > 0 ? room.scale : 1.0f;
    auto width = static_cast<float>(preview_.image->width()) / scale;
    auto height = static_cast<float>(preview_.image->height()) / scale;
    auto shrink = std::min(
        {1.0f, room.width / width, std::max(0.0f, room.height - kStatusBarHeight) / height});
    size = held(width * shrink, height * shrink + kStatusBarHeight);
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
    size = held(width, height + kStatusBarHeight);
  } else {
    size = held(kCardWidth, kCardHeight);
  }
  sized_ = size;
  return size;
}

std::string PreviewWindow::title() const {
  if (!item_) {
    return "Preview";
  }
  return item_->name.empty() ? item_->path : item_->name;
}

// A large picture of the file or folder, with what it is called and what is known of it, in the
// middle of the window: for anything that is not a picture, and for a picture that would not
// decode, which says why.
Element PreviewWindow::card() {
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
  line("kind", item_->folder ? std::string("Folder") : formatSize(item_->size, locale_));
  if (item_->modified) {
    line("modified", "Modified " + formatTime(item_->modified, locale_));
  }
  if (!pending_) {
    auto document = preview_.kind == Preview::Kind::Document;
    switch (preview_.status) {
    case Preview::Status::TooLarge:
      line("why", document ? "This document is too large to preview."
                           : "This picture is too large to preview.");
      break;
    case Preview::Status::Failed:
      if (!preview_.format.empty()) {
        line("why",
             document ? "This document could not be read." : "This picture could not be read.");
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
Element PreviewWindow::text() {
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
  return column("preview", {std::move(shown), statusBar("status", {label("about", about)})},
                {.gap = 0});
}

// A picture, a pixel to a device pixel, over a status line saying what it is: its size and format,
// a font's name, or which of a document's pages it is, with buttons going to the others.
Element PreviewWindow::pictured(const Lifetime &owner) {
  auto picture = image("picture", preview_.image, title(), ImageSize::Pixel);
  picture.width = fill();
  picture.height = fill();
  auto room = column("room", {std::move(picture)});
  room.height = fill();
  std::vector<Element> cells;
  std::string about;
  if (preview_.kind == Preview::Kind::Font) {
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
  return column("preview", {std::move(room), statusBar("status", std::move(cells))}, {.gap = 0});
}

Element PreviewWindow::view(const Lifetime &owner) {
  if (item_ && preview_.status == Preview::Status::Decoded && document_) {
    return text();
  }
  if (item_ && preview_.status == Preview::Status::Decoded && preview_.image) {
    return pictured(owner);
  }
  // What is to come shows nothing until it has decoded, which is soon, rather than a card for a
  // moment first.
  if (item_ && pending_) {
    return column("preview", {filler("waiting")});
  }
  auto shown = card();
  shown.height = fill();
  return column("preview", {std::move(shown)}, {.gap = 0, .inset = 8});
}

Popup PreviewWindow::popup(const Lifetime &owner) {
  opened_ = true;
  auto result = dialog(kPopup, title(), view(owner), kCardWidth, kCardHeight,
                       {owner.token(), [this] { close(); }});
  result.modeless = true;
  result.padding = 0;
  result.fit = [this](const Room &room) { return size(room); };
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
