#include <algorithm>
#include <cmath>
#include <ui/files/info_window.h>
#include <ui/image.h>
#include <utility>

// The window saying what is known of the entries selected in a browser. Everything here runs on
// the build machine; finding it out is in examine.cpp. See library/ui/files.md#info.
namespace desktop::ui::files {
namespace {
// The picture beside the name.
constexpr float kPicture = 48;

std::string counted(const locale::Locale &locale, uint64_t count, const char *one,
                    const char *many) {
  return locale.integer(static_cast<int64_t>(count)) + " " + (count == 1 ? one : many);
}

// What the browser has selected, or the folder it shows.
std::vector<Item> subject(const Browser &browser) {
  std::vector<Item> items;
  for (const auto *item : browser.selectedItems()) {
    items.push_back(*item);
  }
  if (items.empty() && !browser.folder().empty()) {
    Item folder;
    folder.path = browser.folder();
    folder.name = folder.path == "/" ? folder.path : leaf(folder.path);
    folder.folder = true;
    folder.type = "Folder";
    items.push_back(std::move(folder));
  }
  return items;
}

bool same(const Item &a, const Item &b) {
  return a.path == b.path && a.folder == b.folder && a.size == b.size && a.modified == b.modified;
}

Element captioned(std::string key, std::string caption, std::vector<Element> values) {
  auto name = label(key + "-label", std::move(caption), LabelStyle::Secondary);
  return labelled(std::move(key), std::move(name), std::move(values), {.alignTop = true});
}
Element fact(std::string key, std::string caption, std::string value) {
  auto text = paragraph(key + "-value", std::move(value));
  text.width = fill();
  return captioned(std::move(key), std::move(caption), {std::move(text)});
}
} // namespace

void InfoWindow::show(const Browser &browser) {
  shown_ = true;
  look(subject(browser));
}

void InfoWindow::close() {
  if (std::exchange(shown_, false)) {
    look({});
  }
}

void InfoWindow::follow(const Browser &browser) {
  if (!shown_) {
    return;
  }
  auto items = subject(browser);
  if (!std::ranges::equal(items, items_, same)) {
    look(std::move(items));
  }
}

void InfoWindow::look(std::vector<Item> items) {
  if (options_.stop) {
    options_.stop();
  }
  items_ = std::move(items);
  facts_.reset();
  contents_.reset();
  digest_.reset();
  looking_ = ++requests_;
  if (items_.empty() || !options_.look) {
    return;
  }
  std::vector<std::string> paths;
  for (const auto &item : items_) {
    paths.push_back(item.path);
  }
  options_.look(std::move(paths), looking_);
}

void InfoWindow::described(uint64_t request, Facts facts) {
  if (request == looking_) {
    facts_ = std::move(facts);
  }
}
void InfoWindow::measured(uint64_t request, Contents contents) {
  if (request == looking_) {
    contents_ = contents;
  }
}
void InfoWindow::digested(uint64_t request, Digest digest) {
  if (request == calculating_ && digest_) {
    digest_ = std::move(digest);
  }
}

Element InfoWindow::heading() const {
  const auto &first = items_.front();
  bool folders = std::ranges::all_of(items_, &Item::folder);
  auto name = items_.size() == 1 ? first.name : counted(locale_, items_.size(), "item", "items");
  auto thumbnail = items_.size() == 1 && options_.thumbnail ? options_.thumbnail(first) : nullptr;
  auto picture = thumbnail ? image("picture", thumbnail->picture, name)
                           : icon("picture", folders ? Icon::Folder : Icon::File, name);
  picture.width = fixed(kPicture);
  picture.height = fixed(kPicture);
  std::vector<Element> lines;
  lines.push_back(paragraph("name", name, LabelStyle::Heading));
  if (std::ranges::all_of(items_, [&](const auto &item) { return item.type == first.type; })) {
    lines.push_back(label("type", first.type, LabelStyle::Secondary));
  }
  auto words = column("words", std::move(lines), {.gap = 0});
  words.width = fill();
  return row("heading", {std::move(picture), std::move(words)}, {.gap = 8});
}

// How much there is, in units and to the byte, and what it takes on its volume where that reads
// differently; or nothing where it is not known yet.
std::string InfoWindow::size() const {
  bool file = items_.size() == 1 && !items_.front().folder;
  if (file ? !facts_ : !contents_) {
    return {};
  }
  auto bytes = file ? facts_->size : contents_->bytes;
  auto allocated = file ? facts_->allocated : contents_->allocated;
  auto text = formatSize(bytes, locale_);
  if (!file && !contents_->done) {
    return text + "\u2026";
  }
  if (bytes >= 1024) {
    text += " (" + counted(locale_, bytes, "byte", "bytes") + ")";
  }
  if (auto taken = formatSize(allocated, locale_);
      allocated < bytes && taken != formatSize(bytes, locale_)) {
    text += ", " + taken + " on disk";
  }
  return text;
}

// What the one user may do, which the owner's bits and the volume decide, and all of the bits as
// `ls` shows them.
std::string InfoWindow::permissions() const {
  const auto mode = facts_->mode;
  std::vector<std::string> may;
  if (mode & 0400) {
    may.emplace_back("read");
  }
  if (facts_->writable) {
    may.emplace_back("write");
  }
  if (mode & 0100 && !facts_->folder) {
    may.emplace_back("run");
  }
  std::string words;
  for (size_t index = 0; index < may.size(); ++index) {
    words += (index == 0 ? "" : index + 1 == may.size() ? " and " : ", ") + may[index];
  }
  if (words.empty()) {
    words = "none";
  }
  words[0] = static_cast<char>(words[0] - 'a' + 'A');
  if (may.size() == 1) {
    words += " only";
  }
  std::string bits;
  for (int at = 8; at >= 0; --at) {
    bits += mode & (1u << at) ? "xwr"[at % 3] : '-';
  }
  // Setuid, setgid and sticky, in place of an execute bit.
  static constexpr struct {
    uint32_t bit;
    size_t at;
    char set, alone;
  } kSpecial[] = {{04000, 2, 's', 'S'}, {02000, 5, 's', 'S'}, {01000, 8, 't', 'T'}};
  for (const auto &special : kSpecial) {
    if (mode & special.bit) {
      bits[special.at] = bits[special.at] == 'x' ? special.set : special.alone;
    }
  }
  return words + " (" + bits + ")";
}

std::vector<Element> InfoWindow::checksum(const Lifetime &owner) {
  const auto &item = items_.front();
  std::vector<Element> parts;
  if (!digest_) {
    parts.push_back(button("calculate", "Calculate", {owner.token(), [this, path = item.path] {
                                                        digest_ = Digest();
                                                        calculating_ = ++requests_;
                                                        options_.digest(path, calculating_);
                                                      }}));
  } else if (!digest_->done) {
    auto whole = std::max<uint64_t>(facts_->size, 1);
    auto fraction = std::min(1.0, static_cast<double>(digest_->bytes) / static_cast<double>(whole));
    auto far = meter("far", "Calculating the checksum", static_cast<float>(fraction));
    far.width = fill();
    parts.push_back(std::move(far));
    parts.push_back(button("cancel", "Cancel", {owner.token(), [this] {
                                                  options_.stop();
                                                  digest_.reset();
                                                }}));
  } else if (digest_->sha256.empty()) {
    parts.push_back(paragraph("digest", "Could not read the file."));
    parts.back().width = fill();
  } else {
    auto lines = paragraph("digest", digest_->sha256, LabelStyle::Tabular);
    lines.width = fill();
    parts.push_back(std::move(lines));
    parts.push_back(button("copy", "Copy",
                           {owner.token(), [this, text = digest_->sha256] { options_.copy(text); }},
                           options_.copy != nullptr));
  }
  return parts;
}

Popup InfoWindow::popup(const Lifetime &owner) {
  std::vector<Element> parts;
  if (items_.empty()) {
    parts.push_back(label("nothing", "Nothing is selected.", LabelStyle::Secondary));
  } else {
    parts.push_back(heading());
    parts.push_back(etchedLine("rule"));
    const bool one = items_.size() == 1;
    const bool gone = facts_ && !facts_->there;
    std::vector<Element> rows;
    auto place = parent(items_.front().path);
    if (items_.front().path != "/" &&
        std::ranges::all_of(items_, [&](const auto &item) { return parent(item.path) == place; })) {
      rows.push_back(fact("where", "Where:", place));
    }
    if (one && facts_ && !facts_->target.empty()) {
      rows.push_back(fact("target", "Links to:", facts_->target));
    }
    if (gone) {
      parts.push_back(grid("facts", std::move(rows)));
      parts.push_back(label("gone", facts_->target.empty() ? "It is no longer there."
                                                           : "What it links to is not there."));
    } else {
      // A link's folder is measured where it is, not here.
      const bool folder = one && items_.front().folder;
      const bool elsewhere = folder && facts_ && !facts_->target.empty();
      if (!elsewhere) {
        rows.push_back(fact("size", "Size:", size()));
      }
      // The folders selected are among several, but not the one the window is about.
      if ((!one || folder) && !elsewhere) {
        auto folders = one ? 0
                           : static_cast<uint64_t>(std::ranges::count_if(
                                 items_, [](const auto &item) { return item.folder; }));
        rows.push_back(
            fact("contents", "Contains:",
                 contents_ ? counted(locale_, contents_->files, "file", "files") + ", " +
                                 counted(locale_, contents_->folders + folders, "folder", "folders")
                           : ""));
      }
      if (one) {
        if (!facts_ || facts_->modified) {
          rows.push_back(
              fact("modified", "Modified:", facts_ ? formatTime(facts_->modified, locale_) : ""));
        }
        rows.push_back(fact("permissions", "Permissions:", facts_ ? permissions() : ""));
        if (!items_.front().folder && options_.digest) {
          if (facts_) {
            rows.push_back(captioned("checksum", "SHA-256:", checksum(owner)));
          } else {
            rows.push_back(fact("checksum", "SHA-256:", ""));
          }
        }
      }
      parts.push_back(grid("facts", std::move(rows)));
      if (contents_ && contents_->unread) {
        parts.push_back(paragraph("unread",
                                  counted(locale_, contents_->unread, "folder", "folders") +
                                      " could not be read.",
                                  LabelStyle::Secondary));
      }
    }
  }
  auto result = dialog(kPopup, "Info", column("info", std::move(parts), {.gap = 8}), kWidth, 0,
                       {owner.token(), [this] { close(); }});
  result.modeless = true;
  result.fit = [](const Room &room) {
    return Size{kWidth, std::min(std::ceil(room.tall(kWidth)), room.height)};
  };
  return result;
}

Command InfoWindow::command(Browser &browser, bool enabled) {
  Command command;
  command.id = "info";
  command.title = "Info";
  command.keywords = {"properties", "details", "size", "permissions", "checksum", "sha-256"};
  command.chord = Chord::parse("Super+I").value_or(Chord());
  command.enabled = shown_ || enabled;
  command.checked = shown_;
  command.run = [this, &browser] {
    if (shown_) {
      close();
    } else {
      show(browser);
    }
  };
  return command;
}
} // namespace desktop::ui::files
