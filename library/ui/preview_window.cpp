#include <algorithm>
#include <cctype>
#include <string_view>
#include <ui/files/preview_window.h>
#include <ui/image.h>

// The window showing the file selected in a browser. Everything here runs on the build machine;
// decoding and the keys it takes through its owner are in preview.cpp. See
// library/ui/files.md#previews.
namespace desktop::ui::files {
namespace {

// Names whose extension says they are pictures, which show nothing but the picture to come while it
// decodes, rather than a large page for a moment first. Only what is shown waits on this: every
// file is decoded, and its contents decide.
bool namesPicture(std::string_view name) {
  auto dot = name.rfind('.');
  if (dot == std::string_view::npos || dot == 0) {
    return false;
  }
  std::string extension(name.substr(dot + 1));
  std::transform(extension.begin(), extension.end(), extension.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  constexpr std::string_view kPictures[] = {"png",  "jpg", "jpeg", "jpe",  "jfif", "webp",
                                            "avif", "bmp", "dib",  "wbmp", "ico",  "cur"};
  return std::find(std::begin(kPictures), std::end(kPictures), extension) != std::end(kPictures);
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
  item_.reset();
  preview_ = Preview();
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
  preview_ = std::move(preview);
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
    switch (preview_.status) {
    case Preview::Status::TooLarge:
      line("why", "This picture is too large to preview.");
      break;
    case Preview::Status::Failed:
      if (!preview_.format.empty()) {
        line("why", "This picture could not be read.");
      }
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

Element PreviewWindow::view() {
  if (item_ && preview_.status == Preview::Status::Decoded && preview_.image) {
    auto picture = image("picture", preview_.image, title());
    picture.width = fill();
    picture.height = fill();
    auto room = column("room", {std::move(picture)}, {.inset = 8});
    room.height = fill();
    std::string about = locale_.integer(preview_.width) + " × " + locale_.integer(preview_.height) +
                        (preview_.format.empty() ? std::string() : " " + preview_.format) + ", " +
                        formatSize(item_->size, locale_);
    return column("preview", {std::move(room), statusBar("status", {label("about", about)})},
                  {.gap = 0});
  }
  // A picture to come shows nothing until it has decoded, which is soon.
  if (item_ && pending_ && namesPicture(item_->name)) {
    return column("preview", {filler("waiting")});
  }
  auto shown = card();
  shown.height = fill();
  return column("preview", {std::move(shown)}, {.gap = 0, .inset = 8});
}

Popup PreviewWindow::popup(const Lifetime &owner) {
  auto result =
      dialog(kPopup, title(), view(), kWidth, kHeight, {owner.token(), [this] { close(); }});
  result.modeless = true;
  result.padding = 0;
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
